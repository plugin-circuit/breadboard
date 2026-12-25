// Linux (libcurl) and Windows (WinHTTP): a thread sends it, and stops at once when the window closes.
#include "Upload.h"

#include "Platform.h"

#include <atomic>
#include <mutex>
#include <random>
#include <thread>
#include <utility>

#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#	include <winhttp.h>
#else
#	include <curl/curl.h>
#endif

namespace breadboard {

namespace {

constexpr size_t kMaxAnswer = 1u << 20;
constexpr int kTimeoutMs = 120000;

#if defined(_WIN32)

std::string messageOf(DWORD error) {
	wchar_t text[512] = {};
	const auto n = FormatMessageW(FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, GetModuleHandleW(L"winhttp.dll"),
	                              error, 0, text, DWORD(std::size(text)), nullptr);
	std::wstring_view view(text, n);
	while (!view.empty() && (view.back() == L'\n' || view.back() == L'\r')) view.remove_suffix(1);
	return view.empty() ? "Error " + std::to_string(error) : platform::text(std::filesystem::path(view));
}

class Transfer {
public:
	Transfer() : done(CreateEventW(nullptr, FALSE, FALSE, nullptr)), stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr)), closed(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
	~Transfer() {
		for (auto event : {done, stopped, closed}) CloseHandle(event);
	}
	void cancel() { SetEvent(stopped); }

	Upload::Result send(const std::string &address, const std::string &user, const std::string &type, std::string &body) {
		Upload::Result result;
		const std::wstring url = platform::path(address).native();
		URL_COMPONENTS parts{};
		parts.dwStructSize = sizeof(parts);
		parts.dwHostNameLength = parts.dwUrlPathLength = DWORD(-1);
		if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) return {0, "The address isn't valid"};
		const std::wstring host(parts.lpszHostName, parts.dwHostNameLength), path(parts.lpszUrlPath, parts.dwUrlPathLength);
		const auto session = WinHttpOpen(L"Breadboard", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, WINHTTP_FLAG_ASYNC);
		const auto connection = session ? WinHttpConnect(session, host.c_str(), parts.nPort, 0) : nullptr;
		const auto request = connection ? WinHttpOpenRequest(connection, L"POST", path.c_str(), nullptr, nullptr, nullptr, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
		if (request) {
			auto *self = this;
			WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &self, sizeof(self));
			WinHttpSetStatusCallback(request, callback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0);
			WinHttpSetTimeouts(request, 30000, 30000, kTimeoutMs, kTimeoutMs);
			const std::wstring headers = platform::path("Content-Type: " + type + "\r\nX-PluginCircuit-User: " + user).native();
			result = exchange(request, headers, body);
			WinHttpCloseHandle(request);
			WaitForSingleObject(closed, INFINITE); // no callback comes after this one
		} else {
			result.body = messageOf(GetLastError());
		}
		if (connection) WinHttpCloseHandle(connection);
		if (session) WinHttpCloseHandle(session);
		return result;
	}

private:
	// each step answers through the callback; false: failed or cancelled
	bool step(BOOL begun) {
		if (!begun) {
			error = GetLastError();
			return false;
		}
		const HANDLE events[] = {done, stopped};
		if (WaitForMultipleObjects(2, events, FALSE, kTimeoutMs) != WAIT_OBJECT_0) {
			error = ERROR_WINHTTP_TIMEOUT;
			return false;
		}
		return error == 0;
	}
	Upload::Result exchange(HINTERNET request, const std::wstring &headers, std::string &body) {
		Upload::Result result;
		DWORD status = 0, size = sizeof(status);
		if (!step(WinHttpSendRequest(request, headers.c_str(), DWORD(-1), body.data(), DWORD(body.size()), DWORD(body.size()), DWORD_PTR(this))) ||
		    !step(WinHttpReceiveResponse(request, nullptr)) ||
		    !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr))
			return {0, messageOf(error ? error.load() : GetLastError())};
		static thread_local char buffer[16384];
		while (result.body.size() < kMaxAnswer) {
			if (!step(WinHttpReadData(request, buffer, sizeof(buffer), nullptr))) return {0, messageOf(error)};
			if (!read) break;
			result.body.append(buffer, read);
		}
		result.status = int(status);
		return result;
	}
	static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD what, void *info, DWORD length) {
		auto *self = reinterpret_cast<Transfer *>(context);
		if (!self) return;
		if (what == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
			SetEvent(self->closed);
		} else if (what == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
			self->error = static_cast<WINHTTP_ASYNC_RESULT *>(info)->dwError;
			SetEvent(self->done);
		} else if (what == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE || what == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE || what == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) {
			self->read = length;
			SetEvent(self->done);
		}
	}

	HANDLE done, stopped, closed;
	std::atomic<DWORD> error{0}, read{0};
};

#else

class Transfer {
public:
	Transfer() {
		static const auto ready = curl_global_init(CURL_GLOBAL_DEFAULT);
		(void)ready;
		multi = curl_multi_init();
	}
	~Transfer() { curl_multi_cleanup(multi); }
	void cancel() {
		stopped = true;
		curl_multi_wakeup(multi);
	}

	Upload::Result send(const std::string &address, const std::string &user, const std::string &type, std::string &body) {
		Upload::Result result;
		CURL *request = curl_easy_init();
		if (!multi || !request) return {0, "libcurl doesn't start"};
		curl_slist *headers = curl_slist_append(nullptr, ("Content-Type: " + type).c_str());
		headers = curl_slist_append(headers, ("X-PluginCircuit-User: " + user).c_str());
		headers = curl_slist_append(headers, "Expect:");
		char problem[CURL_ERROR_SIZE] = {};
		curl_easy_setopt(request, CURLOPT_URL, address.c_str());
		curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
		curl_easy_setopt(request, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(body.size()));
		curl_easy_setopt(request, CURLOPT_POSTFIELDS, body.data());
		curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, long(kTimeoutMs));
		curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(request, CURLOPT_ERRORBUFFER, problem);
		curl_easy_setopt(request, CURLOPT_WRITEDATA, &result.body);
		curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, +[](char *data, size_t, size_t n, void *to) -> size_t {
			auto &text = *static_cast<std::string *>(to);
			if (text.size() + n > kMaxAnswer) return 0;
			text.append(data, n);
			return n;
		});
		curl_multi_add_handle(multi, request);
		CURLcode code = CURLE_ABORTED_BY_CALLBACK;
		for (int running = 1; running && !stopped;) {
			if (curl_multi_perform(multi, &running) != CURLM_OK) break;
			if (running) curl_multi_poll(multi, nullptr, 0, 1000, nullptr);
		}
		int left = 0;
		while (auto *message = curl_multi_info_read(multi, &left))
			if (message->msg == CURLMSG_DONE) code = message->data.result;
		if (code == CURLE_OK) {
			long status = 0;
			curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &status);
			result.status = int(status);
		} else {
			result = {0, *problem ? problem : curl_easy_strerror(code)};
		}
		curl_multi_remove_handle(multi, request);
		curl_easy_cleanup(request);
		curl_slist_free_all(headers);
		return result;
	}

private:
	CURLM *multi = nullptr;
	std::atomic<bool> stopped{false};
};

#endif

class ThreadedUpload final : public Upload {
public:
	explicit ThreadedUpload(const Request &r) {
		std::random_device random;
		const std::string boundary = "breadboard-" + std::to_string(random()) + std::to_string(random()) + std::to_string(random());
		std::string body = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"meta\"\r\n\r\n" + r.meta;
		// the server doesn't use the file's name: a fixed one needs no escaping
		body += "\r\n--" + boundary + "\r\nContent-Disposition: form-data; name=\"bundle\"; filename=\"plugin.wclap.tar.gz\"\r\n"
		        "Content-Type: application/gzip\r\n\r\n";
		body.append(r.bundle.begin(), r.bundle.end());
		body += "\r\n--" + boundary + "--\r\n";
		std::string user;
		for (char c : r.user)
			if (static_cast<unsigned char>(c) >= 0x20) user += c; // it goes into a header
		thread = std::thread([this, url = r.api + "/v1/uploads", user, type = "multipart/form-data; boundary=" + boundary, body = std::move(body)]() mutable {
			auto answer = transfer.send(url, user, type, body);
			std::lock_guard lock(mutex);
			result = std::move(answer);
		});
	}
	~ThreadedUpload() override {
		transfer.cancel();
		thread.join();
	}
	std::optional<Result> take() override {
		std::lock_guard lock(mutex);
		return std::exchange(result, std::nullopt);
	}

private:
	std::mutex mutex;
	std::optional<Result> result;
	Transfer transfer;
	std::thread thread;
};

} // namespace

std::unique_ptr<Upload> Upload::start(const Request &request) { return std::make_unique<ThreadedUpload>(request); }

} // namespace breadboard
