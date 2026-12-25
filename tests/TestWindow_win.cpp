// The page belongs to another module, so the test reaches it as a developer would: through WebView2's debugging port
// (tests/devtools.ts holds the connection).
#include "TestWindow.h"

#include "Process.h"

#include <choc/gui/choc_MessageLoop.h>
#include <choc/gui/choc_WebView.h>

#include <dbghelp.h>
#pragma comment(lib, "dbghelp")

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

namespace testwindow {

namespace {

HWND window = nullptr;
std::unique_ptr<Process> devtools;
std::vector<std::unique_ptr<choc::ui::WebView>> ours;
std::wstring target;
std::atomic<bool> answering{false};
char plugins; // the plugin's page, as a Web

std::string request(const std::string &json, const std::function<void()> &eachRound) {
	std::atomic<bool> done{false};
	std::string line;
	devtools->write(json + "\n");
	std::thread reader([&] {
		line = devtools->readLine();
		done = true;
	});
	while (!done) pump(0.005, eachRound); // devtools.ts gives up by itself
	reader.join();
	return line;
}

HWND childOf(HWND parent, const wchar_t *kind) {
	struct Search {
		const wchar_t *kind;
		HWND found = nullptr;
	} search{kind};
	EnumChildWindows(parent, [](HWND h, LPARAM to) -> BOOL {
		auto &s = *reinterpret_cast<Search *>(to);
		wchar_t name[64] = {};
		GetClassNameW(h, name, 64);
		if (std::wcscmp(name, s.kind) != 0 || !IsWindowVisible(h)) return TRUE;
		s.found = h;
		return FALSE;
	}, LPARAM(&search));
	return search.found;
}

// the dialog runs its own loop on the main thread: answered from here
void answerDialogs() {
	for (;; Sleep(100)) {
		if (!answering) continue;
		HWND dialog = nullptr;
		while ((dialog = FindWindowExW(nullptr, dialog, L"#32770", nullptr))) {
			DWORD process = 0;
			GetWindowThreadProcessId(dialog, &process);
			if (process != GetCurrentProcessId() || !IsWindowVisible(dialog)) continue;
			Sleep(500);
			// the dialog fills in its own suggestion while it opens: until ours stays
			for (int tries = 0; tries < 20 && !target.empty(); ++tries) {
				const HWND name = childOf(dialog, L"Edit");
				wchar_t now[1024] = {};
				if (name) SendMessageW(name, WM_GETTEXT, 1024, LPARAM(now));
				if (target == now) break;
				if (name) SendMessageW(name, EM_SETSEL, 0, -1), SendMessageW(name, EM_REPLACESEL, FALSE, LPARAM(target.c_str()));
				Sleep(250);
			}
			PostMessageW(dialog, WM_COMMAND, target.empty() ? IDCANCEL : IDOK, 0);
			Sleep(500);
			break;
		}
	}
}

// a crash says nothing on Windows: where each exception comes from, in any module (some are caught and harmless)
LONG CALLBACK report(EXCEPTION_POINTERS *e) {
	static std::atomic<int> reports{0};
	const DWORD code = e->ExceptionRecord->ExceptionCode;
	if ((code != 0xe06d7363 /* C++ */ && code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW) || reports++ >= 6) return EXCEPTION_CONTINUE_SEARCH;
	const HANDLE process = GetCurrentProcess();
	static const bool ready = SymInitialize(process, nullptr, TRUE);
	SymRefreshModuleList(process);
	std::fprintf(stderr, "exception %08lx on thread %lu%s\n", code, GetCurrentThreadId(), ready ? "" : " (no symbols)");
	CONTEXT context = *e->ContextRecord;
	STACKFRAME64 frame{};
	frame.AddrPC = {context.Rip, 0, AddrModeFlat}, frame.AddrFrame = {context.Rbp, 0, AddrModeFlat}, frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
	for (int i = 0; i < 24 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); ++i) {
		alignas(SYMBOL_INFO) char space[sizeof(SYMBOL_INFO) + 512] = {};
		auto *symbol = reinterpret_cast<SYMBOL_INFO *>(space);
		symbol->SizeOfStruct = sizeof(SYMBOL_INFO), symbol->MaxNameLen = 500;
		IMAGEHLP_LINE64 line{sizeof(line)};
		IMAGEHLP_MODULE64 module{sizeof(module)};
		DWORD64 offset = 0;
		DWORD column = 0;
		SymGetModuleInfo64(process, frame.AddrPC.Offset, &module);
		const bool named = SymFromAddr(process, frame.AddrPC.Offset, &offset, symbol), placed = SymGetLineFromAddr64(process, frame.AddrPC.Offset, &column, &line);
		std::fprintf(stderr, "  %s!%s %s:%lu\n", module.ModuleName, named ? symbol->Name : "?", placed ? line.FileName : "", placed ? line.LineNumber : 0);
	}
	std::fflush(stderr);
	return EXCEPTION_CONTINUE_SEARCH;
}

std::string quoted(const std::string &text) { return choc::json::toString(choc::value::createString(text)); }

} // namespace

void start() {
	AddVectoredExceptionHandler(1, report);
	OleInitialize(nullptr);
	choc::messageloop::initialise();
	const char *bun = std::getenv("BREADBOARD_TEST_BUN"), *script = std::getenv("BREADBOARD_TEST_DEVTOOLS");
	if (!bun || !script) std::puts("BREADBOARD_TEST_BUN and BREADBOARD_TEST_DEVTOOLS aren't set"), std::_Exit(1);
	devtools = std::make_unique<Process>(std::vector<std::string>{bun, script}, true);
	const auto port = devtools->readLine();
	_putenv_s("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", ("--remote-debugging-port=" + port).c_str());
	std::thread(answerDialogs).detach();
}

clap_window open(uint32_t width, uint32_t height) {
	WNDCLASSW kind{};
	kind.lpfnWndProc = DefWindowProcW;
	kind.hInstance = GetModuleHandleW(nullptr);
	kind.lpszClassName = L"BreadboardTestHost";
	RegisterClassW(&kind);
	window = CreateWindowW(kind.lpszClassName, L"test", WS_POPUP, 0, 0, int(width), int(height), nullptr, nullptr, kind.hInstance, nullptr);
	ShowWindow(window, SW_SHOWNOACTIVATE);
	clap_window w{};
	w.api = CLAP_WINDOW_API_WIN32;
	w.win32 = window;
	return w;
}

void close(const clap_window &w) { DestroyWindow(HWND(w.win32)); }

void pump(double seconds, const std::function<void()> &eachRound) {
	const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
	do {
		for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
		eachRound();
		Sleep(2);
	} while (std::chrono::steady_clock::now() < end);
}

Web find(const clap_window &) { return &plugins; }

Web show(const std::string &html, const std::function<void()> &eachRound) {
	auto web = std::make_unique<choc::ui::WebView>();
	const HWND view = HWND(web->getViewHandle());
	SetWindowLongPtrW(view, GWL_STYLE, WS_CHILD);
	SetParent(view, window);
	SetWindowPos(view, HWND_TOP, 0, 0, 640, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
	for (int i = 0; i < 500 && !web->isReady(); ++i) pump(0.02, eachRound);
	web->setHTML(html);
	ours.push_back(std::move(web));
	return ours.back().get();
}

std::string js(Web web, const std::string &code, const std::function<void()> &eachRound) {
	if (web == &plugins) return choc::json::parseValue(request("{\"code\":" + quoted(code) + "}", eachRound)).getWithDefault<std::string>("");
	auto answer = std::make_shared<std::string>();
	auto done = std::make_shared<bool>(false);
	static_cast<choc::ui::WebView *>(web)->evaluateJavascript(code, [answer, done](const std::string &error, const choc::value::ValueView &value) {
		if (!error.empty()) *answer = "JS error: " + error;
		else if (value.isBool()) *answer = value.getBool() ? "1" : "0";
		else if (value.isString()) *answer = value.getWithDefault<std::string>("");
		else if (!value.isVoid()) *answer = choc::json::toString(value);
		*done = true;
	});
	for (int i = 0; i < 1000 && !*done; ++i) pump(0.005, eachRound);
	return *done ? *answer : "JS timed out";
}

void picture(Web, const std::string &file, const std::function<void()> &eachRound) { request("{\"picture\":" + quoted(file) + "}", eachRound); }

void saveTo(const std::filesystem::path &file) {
	target = file.wstring();
	answering = true;
}

} // namespace testwindow
