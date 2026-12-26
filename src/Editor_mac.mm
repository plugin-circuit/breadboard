#include "Editor.h"

#include "Page.h"
#include "Plugin.h"

#include <choc/gui/choc_MessageLoop.h>

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <cstring>

@interface BreadboardContainerView : NSView
@end
@implementation BreadboardContainerView
- (BOOL)isFlipped {
	return YES;
}
@end

namespace breadboard {

namespace {

class MacEditor final : public Editor {
public:
	explicit MacEditor(Plugin &p) : plugin(p) {}
	~MacEditor() override {
		timer = {};
		plugin.releaseNotes();
		system.reset();
		web.reset();
		[container removeFromSuperview];
	}

	bool create() {
		web = makePage(plugin);
		if (!web) return false;
		container = [[BreadboardContainerView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
		container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
		container.wantsLayer = YES;
		container.layer.backgroundColor = [NSColor colorWithSRGBRed:0x0d / 255.0 green:0x0b / 255.0 blue:0x10 / 255.0 alpha:1].CGColor;
		NSView *view = (__bridge NSView *)web->getViewHandle();
		view.frame = container.bounds;
		view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
		[container addSubview:view];
		system = PageWindow::create(web->getViewHandle());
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

private:
	Plugin &plugin;
	std::unique_ptr<choc::ui::WebView> web;
	BreadboardContainerView *container = nil;
	choc::messageloop::Timer timer;
};

} // namespace

const char *Editor::windowApi() { return CLAP_WINDOW_API_COCOA; }

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<MacEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
