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
	void snapshot(double x, double y, double w, double h, std::function<void(std::vector<uint8_t>)> done) override {
		auto *configuration = [WKSnapshotConfiguration new];
		configuration.rect = NSMakeRect(x, y, w, h);
		std::weak_ptr<bool> open = alive;
		[(__bridge WKWebView *)web->getViewHandle() takeSnapshotWithConfiguration:configuration
		                                                        completionHandler:^(NSImage *image, NSError *) {
			                                                        if (open.expired()) return;
			                                                        NSData *tiff = image.TIFFRepresentation;
			                                                        NSData *png = tiff ? [[NSBitmapImageRep imageRepWithData:tiff] representationUsingType:NSBitmapImageFileTypePNG properties:@{}] : nil;
			                                                        const auto *bytes = static_cast<const uint8_t *>(png.bytes);
			                                                        done(png ? std::vector<uint8_t>(bytes, bytes + png.length) : std::vector<uint8_t>());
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

const char *Editor::windowApi() { return CLAP_WINDOW_API_COCOA; }

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<MacEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
