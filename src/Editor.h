#pragma once
// The plugin's window: a webview showing the page in platform::resources(), which holds the code editor and the Faust
// compiler. Main thread only.
#include <clap/clap.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace breadboard {

class Plugin;

class Editor {
public:
	virtual ~Editor() = default;
	static std::unique_ptr<Editor> create(Plugin &plugin); // nullptr if the webview doesn't start
	static const char *windowApi();                         // CLAP_WINDOW_API_...

	virtual bool setParent(const clap_window *window) = 0;
	virtual void setSize(uint32_t w, uint32_t h) = 0;
	virtual void setVisible(bool visible) = 0;
	virtual double scale() const { return 1; } // Windows: the pixels per CSS pixel; the host's sizes are in pixels there
	virtual void setScale(double) {}            // the host's idea of it
	virtual void pump() {} // Linux: from the host's timer, runs the window's events

	// Asks where to save. `done` gets an error, or the path, or neither when the user cancelled; not called once the
	// window is gone.
	using Saved = std::function<void(const std::string &error, const std::string &path)>;
	virtual void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) = 0;
	// A PNG of part of the page, empty if it failed; not called once the window is gone.
	virtual void snapshot(double x, double y, double width, double height, std::function<void(std::vector<uint8_t> png)> done) = 0;
	virtual void openInBrowser(const std::string &url) = 0;

	static constexpr uint32_t kWidth = 980, kHeight = 640, kMinWidth = 640, kMinHeight = 400;
	uint32_t width = kWidth, height = kHeight; // as the host counts
};

} // namespace breadboard
