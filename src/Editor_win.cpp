#include "Editor.h"

#include "Page.h"
#include "Plugin.h"

#include <choc/gui/choc_MessageLoop.h>

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>


#include <algorithm>
#include <cmath>
#include <cstring>

namespace breadboard {

namespace {

HINSTANCE thisModule() {
	HMODULE m = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&thisModule), &m);
	return m;
}

// CHOC makes its window a hidden popup; ours starts as one too, until the host names its parent
void adopt(HWND child, HWND parent) {
	const auto style = GetWindowLongPtrW(child, GWL_STYLE);
	SetWindowLongPtrW(child, GWL_STYLE, (style & ~LONG_PTR(WS_POPUP)) | LONG_PTR(WS_CHILD | WS_CLIPSIBLINGS));
	SetParent(child, parent);
	SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

constexpr UINT kAskForSize = WM_APP + 1; // to the container, with width and height

class WinEditor final : public Editor {
public:
	explicit WinEditor(Plugin &p) : plugin(p) {}
	~WinEditor() override {
		timer = {};
		plugin.releaseNotes();
		system.reset();
		web.reset();
		if (container) {
			SetWindowLongPtrW(container, GWLP_USERDATA, 0);
			DestroyWindow(container);
		}
	}

	bool create() {
		static const wchar_t *const kClass = L"BreadboardEditorWindow";
		WNDCLASSEXW wc{};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = proc;
		wc.hInstance = thisModule();
		wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
		wc.hbrBackground = CreateSolidBrush(RGB(0x0d, 0x0b, 0x10));
		wc.lpszClassName = kClass;
		if (!RegisterClassExW(&wc)) DeleteObject(wc.hbrBackground); // another window of ours registered it
		container = CreateWindowExW(0, kClass, L"Breadboard", WS_POPUP | WS_CLIPCHILDREN, 0, 0, int(width), int(height), nullptr, nullptr, thisModule(), nullptr);
		if (!container) return false;
		SetWindowLongPtrW(container, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
		rescale();
		web = makePage(plugin);
		if (!web) return false;
		adopt(view(), container);
		system = PageWindow::create(view());
		SetWindowPos(view(), nullptr, 0, 0, int(width), int(height), SWP_NOZORDER | SWP_NOACTIVATE);
		ShowWindow(view(), SW_SHOWNA);
		timer = choc::messageloop::Timer(50, [this] {
			plugin.housekeeping();
			plugin.serveAgent();
			return true;
		});
		return true;
	}

	bool setParent(const clap_window *window) override {
		if (!window || std::strcmp(window->api, CLAP_WINDOW_API_WIN32) != 0 || !window->win32) return false;
		adopt(container, HWND(window->win32));
		parented = true;
		if (scale() != sizedFor) { // not the monitor the host said: ask once it is done, it may repeat the old size first
			rescale();
			PostMessageW(container, kAskForSize, width, height);
		}
		setSize(width, height);
		ShowWindow(container, SW_SHOWNA);
		return true;
	}
	void setSize(uint32_t w, uint32_t h) override {
		width = w;
		height = h;
		sizedFor = scale();
		SetWindowPos(container, nullptr, 0, 0, int(w), int(h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); // WM_SIZE does the rest
	}
	// WebView2 draws the page for the DPI of our window, so that is our scale, too; the host's word counts until there is one
	double scale() const override { return !parented && hostScale > 0 ? hostScale : GetDpiForWindow(container) / double(USER_DEFAULT_SCREEN_DPI); }
	void setScale(double scale) override {
		if (parented || !(scale > 0)) return;
		hostScale = scale;
		rescale();
	}
	void setVisible(bool visible) override { ShowWindow(container, visible ? SW_SHOWNA : SW_HIDE); }

private:
	HWND view() const { return HWND(web->getViewHandle()); }

	// `width` and `height` for the scale we have now
	void rescale() {
		const double by = scale() / sizedFor;
		sizedFor = scale();
		width = uint32_t(std::lround(width * by));
		height = uint32_t(std::lround(height * by));
	}
	// another monitor, or another setting there: the same size for the page, unless the host has seen to it
	void scaleChanged() {
		if (!parented || scale() == sizedFor) return;
		rescale();
		askForSize(width, height);
	}
	void askForSize(uint32_t w, uint32_t h) {
		if (plugin.requestResize(w, h)) return; // set_size follows
		RECT now{};
		GetClientRect(container, &now);
		width = uint32_t(now.right);
		height = uint32_t(now.bottom);
	}

	static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
		if (auto *self = reinterpret_cast<WinEditor *>(GetWindowLongPtrW(window, GWLP_USERDATA)); self && self->web) {
			if (message == WM_SIZE) SetWindowPos(self->view(), nullptr, 0, 0, LOWORD(lp), HIWORD(lp), SWP_NOZORDER | SWP_NOACTIVATE);
			if (message == WM_DPICHANGED_AFTERPARENT) self->scaleChanged();
			if (message == kAskForSize) self->askForSize(uint32_t(wp), uint32_t(lp));
		}
		return DefWindowProcW(window, message, wp, lp);
	}

	Plugin &plugin;
	HWND container = nullptr;
	bool parented = false;
	double hostScale = 0, sizedFor = 1;
	std::unique_ptr<choc::ui::WebView> web;
	choc::messageloop::Timer timer;
};

} // namespace

const char *Editor::windowApi() { return CLAP_WINDOW_API_WIN32; }

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<WinEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
