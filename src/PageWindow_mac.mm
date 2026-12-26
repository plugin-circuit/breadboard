#include "PageWindow.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

namespace breadboard {

namespace {

class MacPageWindow final : public PageWindow {
public:
	explicit MacPageWindow(void *v) : view(v) {}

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
		[(__bridge WKWebView *)view takeSnapshotWithConfiguration:configuration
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
	void *const view; // the WKWebView, which outlives this
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

std::unique_ptr<PageWindow> PageWindow::create(void *view) { return std::make_unique<MacPageWindow>(view); }

} // namespace breadboard
