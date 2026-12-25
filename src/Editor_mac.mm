#include "Editor.h"

#include "Plugin.h"
#include "core/Util.h"

#include <choc/gui/choc_MessageLoop.h>
#include <choc/gui/choc_WebView.h>

#import <Cocoa/Cocoa.h>

#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iterator>

@interface BreadboardContainerView : NSView
@end
@implementation BreadboardContainerView
- (BOOL)isFlipped {
	return YES;
}
@end

namespace breadboard {

namespace fs = std::filesystem;

namespace {

// <bundle>/Contents/Resources/breadboard, from wherever this code was loaded
fs::path pageFolder() {
	static const char anchor = 0;
	Dl_info info{};
	if (!dladdr(&anchor, &info) || !info.dli_fname) return {};
	return fs::path(info.dli_fname).parent_path().parent_path() / "Resources" / "breadboard";
}

const char *mimeType(const fs::path &file) {
	const auto ext = file.extension();
	if (ext == ".html") return "text/html";
	if (ext == ".js") return "text/javascript";
	if (ext == ".css") return "text/css";
	if (ext == ".wasm") return "application/wasm";
	return "application/octet-stream";
}

using Resource = choc::ui::WebView::Options::Resource;

std::optional<Resource> readFile(const fs::path &file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return {};
	Resource r;
	r.data.assign(std::istreambuf_iterator<char>(in), {});
	r.mimeType = mimeType(file);
	return r;
}

std::optional<Resource> serve(std::string path) {
	path = path.substr(0, path.find_first_of("?#"));
	const auto relative = fs::path(path == "/" ? "index.html" : path.substr(path.find_first_not_of('/'))).lexically_normal();
	if (relative.empty() || *relative.begin() == "..") return {};
	// the user's own build of Faust goes first (LGPL-2.1: it's replaceable without touching our signed bundle)
	if (*relative.begin() == "faust")
		if (auto own = readFile(plugincircuit::Paths::root() / "breadboard" / relative)) return own;
	return readFile(pageFolder() / relative);
}

class MacEditor final : public Editor {
public:
	explicit MacEditor(Plugin &p) : plugin(p) {}
	~MacEditor() override {
		timer = {};
		plugin.releaseNotes();
		web.reset();
		[container removeFromSuperview];
	}

	bool create() {
		choc::ui::WebView::Options options;
		options.acceptsFirstMouseClick = true;
		options.transparentBackground = true;
		options.fetchResource = serve;
		web = std::make_unique<choc::ui::WebView>(options);
		if (!web->loadedOK()) return false;
		web->bind("breadboardRequest", [this](const choc::value::ValueView &args) -> choc::value::Value {
			if (!args.isArray() || args.size() < 2 || !args[0].isString()) return {};
			return plugin.request(args[0].getWithDefault<std::string>(""), args[1]);
		});
		container = [[BreadboardContainerView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
		container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
		container.wantsLayer = YES;
		container.layer.backgroundColor = [NSColor colorWithSRGBRed:0x0d / 255.0 green:0x0b / 255.0 blue:0x10 / 255.0 alpha:1].CGColor;
		NSView *view = (__bridge NSView *)web->getViewHandle();
		view.frame = container.bounds;
		view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
		[container addSubview:view];
		timer = choc::messageloop::Timer(50, [this] {
			plugin.housekeeping(); // some hosts are slow to answer request_callback
			plugin.serveAgent();
			return true;
		});
		return true;
	}

	bool setParent(const clap_window *window) override {
		if (!window || std::strcmp(window->api, CLAP_WINDOW_API_COCOA) != 0) return false;
		[(__bridge NSView *)window->cocoa addSubview:container];
		return true;
	}
	void setSize(uint32_t w, uint32_t h) override {
		width = w;
		height = h;
		[container setFrameSize:NSMakeSize(w, h)];
	}
	void setVisible(bool visible) override { container.hidden = !visible; }

	void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) override {
		NSSavePanel *panel = [NSSavePanel savePanel];
		panel.nameFieldStringValue = @(name.c_str());
		NSData *contents = [NSData dataWithBytes:data.data() length:data.size()];
		std::weak_ptr<bool> open = alive;
		[panel beginWithCompletionHandler:^(NSModalResponse response) {
			std::string problem, path;
			if (response == NSModalResponseOK) {
				NSError *error = nil;
				if ([contents writeToURL:panel.URL options:NSDataWritingAtomic error:&error]) path = panel.URL.path.UTF8String;
				else problem = error.localizedDescription.UTF8String;
			}
			if (!open.expired()) done(problem, path);
		}];
	}
	void openInBrowser(const std::string &url) override {
		if (NSURL *address = [NSURL URLWithString:@(url.c_str())]) [NSWorkspace.sharedWorkspace openURL:address];
	}

private:
	Plugin &plugin;
	std::unique_ptr<choc::ui::WebView> web;
	BreadboardContainerView *container = nil;
	choc::messageloop::Timer timer;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<MacEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
