#include "Editor.h"

#include "Page.h"
#include "Platform.h"
#include "Plugin.h"

#include <choc/gui/choc_MessageLoop.h>

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>

#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <optional>

namespace Gdiplus { // its headers use min and max without std::
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>

namespace breadboard {

namespace {

std::wstring wide(const std::string &utf8) { return platform::path(utf8).wstring(); }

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

std::vector<uint8_t> pngOf(HBITMAP picture, int x, int y, int w, int h) {
	std::vector<uint8_t> out;
	ULONG_PTR token = 0;
	Gdiplus::GdiplusStartupInput input;
	if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return out;
	{
		Gdiplus::Bitmap whole(picture, nullptr);
		const std::unique_ptr<Gdiplus::Bitmap> part(whole.Clone(x, y, w, h, PixelFormat24bppRGB));
		const CLSID png = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
		IStream *stream = nullptr;
		if (part && CreateStreamOnHGlobal(nullptr, TRUE, &stream) == S_OK) {
			STATSTG info{};
			if (part->Save(stream, &png) == Gdiplus::Ok && stream->Stat(&info, STATFLAG_NONAME) == S_OK) {
				out.resize(size_t(info.cbSize.QuadPart));
				ULONG read = 0;
				stream->Seek({}, STREAM_SEEK_SET, nullptr);
				if (stream->Read(out.data(), ULONG(out.size()), &read) != S_OK || read != out.size()) out.clear();
			}
			stream->Release();
		}
	}
	Gdiplus::GdiplusShutdown(token);
	return out;
}

constexpr UINT kAskForSize = WM_APP + 1; // to the container, with width and height

class WinEditor final : public Editor {
public:
	explicit WinEditor(Plugin &p) : plugin(p) {}
	~WinEditor() override {
		timer = {};
		plugin.releaseNotes();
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

	void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) override {
		// later: the dialog runs a message loop, which WebView2 doesn't allow inside a call from the page
		std::weak_ptr<bool> open = alive;
		choc::messageloop::postMessage([this, open, name, data = std::move(data), done = std::move(done)] {
			if (open.expired()) return;
			std::wstring file = wide(name);
			file.resize(32768);
			OPENFILENAMEW dialog{};
			dialog.lStructSize = sizeof(dialog);
			dialog.hwndOwner = GetAncestor(container, GA_ROOT);
			dialog.lpstrFile = file.data();
			dialog.nMaxFile = DWORD(file.size());
			dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
			const bool chosen = GetSaveFileNameW(&dialog);
			if (open.expired()) return;
			if (!chosen) return done("", "");
			const std::filesystem::path path(file.c_str());
			std::ofstream out(path, std::ios::binary);
			out.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
			out.close();
			if (out) done("", platform::text(path));
			else done("The file couldn't be written", "");
		});
	}

	void snapshot(double x, double y, double w, double h, std::function<void(std::vector<uint8_t>)> done) override {
		RECT client{};
		GetClientRect(container, &client);
		const int fullW = client.right, fullH = client.bottom;
		std::vector<uint8_t> png;
		HDC screen = GetDC(nullptr);
		HDC memory = CreateCompatibleDC(screen);
		HBITMAP bitmap = CreateCompatibleBitmap(screen, std::max(fullW, 1), std::max(fullH, 1));
		const auto before = SelectObject(memory, bitmap);
		const bool drawn = PrintWindow(container, memory, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT: what the GPU draws, too */);
		SelectObject(memory, before);
		if (drawn) {
			const double s = scale(); // the page counts in CSS pixels
			const int left = std::clamp(int(x * s), 0, fullW), top = std::clamp(int(y * s), 0, fullH);
			const int right = std::clamp(int((x + w) * s), left, fullW), bottom = std::clamp(int((y + h) * s), top, fullH);
			if (right > left && bottom > top) png = pngOf(bitmap, left, top, right - left, bottom - top);
		}
		DeleteObject(bitmap);
		DeleteDC(memory);
		ReleaseDC(nullptr, screen);
		done(std::move(png));
	}

	void openInBrowser(const std::string &url) override {
		// only addresses: ShellExecute would also start programs
		if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}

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
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

const char *Editor::windowApi() { return CLAP_WINDOW_API_WIN32; }

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<WinEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
