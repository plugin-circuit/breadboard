#pragma once
// What the page asks of the system around its webview: a place to save, a picture of itself, the browser. Main thread
// only. Breadboard's window and Plugin Circuit's have one each, which goes before the webview does.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace breadboard {

class PageWindow {
public:
	// `view`: what CHOC's WebView::getViewHandle() says, already inside our own window
	static std::unique_ptr<PageWindow> create(void *view);
	virtual ~PageWindow() = default;

	// Asks where to save. `done` gets an error, or the path, or neither when the user cancelled; not called once this is
	// gone.
	using Saved = std::function<void(const std::string &error, const std::string &path)>;
	virtual void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) = 0;
	// A PNG of part of the page, empty if it failed; not called once this is gone.
	virtual void snapshot(double x, double y, double width, double height, std::function<void(std::vector<uint8_t> png)> done) = 0;
	virtual void openInBrowser(const std::string &url) = 0;
};

} // namespace breadboard
