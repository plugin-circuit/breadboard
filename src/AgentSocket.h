#pragma once
// How breadboard-mcp reaches a Breadboard window: a Unix socket per window (Windows has them too) in a folder only this
// user can open. One connection carries one request: a line of JSON each way.
#include "Platform.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <winsock2.h>
#	include <afunix.h>
#else
#	include <poll.h>
#	include <sys/socket.h>
#	include <sys/stat.h>
#	include <sys/un.h>
#	include <unistd.h>
#endif

namespace breadboard::agent {

inline constexpr size_t kMaxMessage = 8u << 20;

#if defined(_WIN32)
using Socket = SOCKET;
inline constexpr Socket kNoSocket = INVALID_SOCKET;
inline void closeSocket(Socket s) { closesocket(s); }
inline int waitFor(pollfd *p, int timeoutMs) { return WSAPoll(p, 1, timeoutMs); }
inline bool interrupted() { return false; }
inline bool refused() { return WSAGetLastError() == WSAECONNREFUSED; }
#else
using Socket = int;
inline constexpr Socket kNoSocket = -1;
inline void closeSocket(Socket s) { close(s); }
inline int waitFor(pollfd *p, int timeoutMs) { return poll(p, 1, timeoutMs); }
inline bool interrupted() { return errno == EINTR; }
inline bool refused() { return errno == ECONNREFUSED; }
#endif

// "" if there is none, or someone else made it. Socket paths must stay under 104 characters: so /tmp, not the home folder.
inline std::string socketFolder() {
#if defined(_WIN32)
	const wchar_t *local = _wgetenv(L"LOCALAPPDATA"); // only this user can open it
	if (!local) return {};
	const auto dir = std::filesystem::path(local) / "Breadboard" / "windows";
	std::error_code ec;
	std::filesystem::create_directories(dir, ec);
	return ec ? std::string() : platform::text(dir);
#else
	const std::string dir = "/tmp/plugincircuit-breadboard-" + std::to_string(getuid());
	mkdir(dir.c_str(), 0700);
	struct stat info {};
	if (lstat(dir.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != getuid() || (info.st_mode & 077)) return {};
	return dir;
#endif
}

inline std::optional<sockaddr_un> addressOf(const std::string &path) {
	sockaddr_un a{};
	if (path.size() >= sizeof(a.sun_path)) return {};
	a.sun_family = AF_UNIX;
	path.copy(a.sun_path, sizeof(a.sun_path) - 1);
	return a;
}

inline void remove(const std::string &path) {
	std::error_code ec;
	std::filesystem::remove(platform::path(path), ec);
}

inline void quietly([[maybe_unused]] Socket s) { // a vanished peer is an error, not a signal
#if defined(__APPLE__)
	const int on = 1;
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}

inline Socket openSocket() {
#if defined(_WIN32)
	static const bool started = [] {
		WSADATA data;
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	if (!started) return kNoSocket;
#endif
	const Socket s = socket(AF_UNIX, SOCK_STREAM, 0);
	if (s != kNoSocket) quietly(s);
	return s;
}

inline bool sendLine(Socket s, std::string text) {
#if defined(__linux__)
	constexpr int flags = MSG_NOSIGNAL;
#else
	constexpr int flags = 0;
#endif
	text += '\n';
	for (size_t at = 0; at < text.size();) {
		const auto part = std::min<size_t>(text.size() - at, 1u << 20);
#if defined(_WIN32)
		const auto n = send(s, text.data() + at, int(part), flags);
#else
		const auto n = send(s, text.data() + at, part, flags);
#endif
		if (n < 0 && interrupted()) continue;
		if (n <= 0) return false;
		at += size_t(n);
	}
	return true;
}

// Waits up to `timeoutMs` for each part of the line.
inline std::optional<std::string> receiveLine(Socket s, int timeoutMs) {
	std::string text;
	char buffer[16384];
	while (text.size() < kMaxMessage) {
		pollfd p{s, POLLIN, 0};
		const int ready = waitFor(&p, timeoutMs);
		if (ready < 0 && interrupted()) continue;
		if (ready <= 0) return {};
		const auto n = recv(s, buffer, int(sizeof(buffer)), 0);
		if (n <= 0) return {};
		text.append(buffer, size_t(n));
		if (const auto end = text.find('\n'); end != std::string::npos) return text.substr(0, end);
	}
	return {};
}

} // namespace breadboard::agent
