#include "PageWindow.h"

#include "Platform.h"

#include <choc/gui/choc_MessageLoop.h>

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>

#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace Gdiplus { // its headers use min and max without std::
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>

namespace breadboard {

namespace {

std::wstring wide(const std::string &utf8) { return platform::path(utf8).wstring(); }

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

class WinPageWindow final : public PageWindow {
public:
	explicit WinPageWindow(HWND v) : view(v) {}

	void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) override {
		// later: the dialog runs a message loop, which WebView2 doesn't allow inside a call from the page
		std::weak_ptr<bool> open = alive;
		choc::messageloop::postMessage([this, open, name, data = std::move(data), done = std::move(done)] {
			if (open.expired()) return;
			std::wstring file = wide(name);
			file.resize(32768);
			OPENFILENAMEW dialog{};
			dialog.lStructSize = sizeof(dialog);
			dialog.hwndOwner = GetAncestor(view, GA_ROOT);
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
		const HWND container = GetParent(view); // our window, drawn by us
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
			const double s = GetDpiForWindow(container) / double(USER_DEFAULT_SCREEN_DPI); // the page counts in CSS pixels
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
	const HWND view; // CHOC's window, which outlives this
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

std::unique_ptr<PageWindow> PageWindow::create(void *view) { return std::make_unique<WinPageWindow>(HWND(view)); }

} // namespace breadboard
