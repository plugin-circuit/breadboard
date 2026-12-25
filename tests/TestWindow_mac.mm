// The window is never shown.
#include "TestWindow.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#import <objc/runtime.h>

#include <vector>

namespace testwindow {

namespace {

NSWindow *window = nil;
NSURL *target = nil;
std::vector<WKWebView *> ours;

WKWebView *findIn(NSView *view) {
	if ([view isKindOfClass:[WKWebView class]]) return (WKWebView *)view;
	for (NSView *child in view.subviews)
		if (WKWebView *found = findIn(child)) return found;
	return nil;
}

} // namespace

void start() {
	[NSApplication sharedApplication];
	[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
}

clap_window open(uint32_t width, uint32_t height) {
	window = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, width, height)
	                                     styleMask:NSWindowStyleMaskTitled
	                                       backing:NSBackingStoreBuffered
	                                         defer:NO];
	window.releasedWhenClosed = NO;
	return {CLAP_WINDOW_API_COCOA, {(__bridge void *)window.contentView}};
}

void close(const clap_window &) {
	[window close];
	window = nil;
}

void pump(double seconds, const std::function<void()> &eachRound) {
	@autoreleasepool {
		[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
	}
	eachRound();
}

Web find(const clap_window &parent) { return (__bridge void *)findIn((__bridge NSView *)parent.cocoa); }

Web show(const std::string &html, const std::function<void()> &) {
	WKWebView *web = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 640, 400)];
	[window.contentView addSubview:web];
	[web loadHTMLString:@(html.c_str()) baseURL:nil];
	ours.push_back(web);
	return (__bridge void *)web;
}

std::string js(Web web, const std::string &code, const std::function<void()> &eachRound) {
	__block std::string result;
	__block bool done = false;
	[(__bridge WKWebView *)web evaluateJavaScript:@(code.c_str())
	                            completionHandler:^(id value, NSError *error) {
		                            result = error ? std::string("JS error: ") + error.description.UTF8String : value ? [[value description] UTF8String] : "";
		                            done = true;
	                            }];
	for (int i = 0; i < 500 && !done; ++i) pump(0.01, eachRound);
	return done ? result : "JS timed out";
}

void picture(Web web, const std::string &file, const std::function<void()> &eachRound) {
	__block bool written = false;
	[(__bridge WKWebView *)web takeSnapshotWithConfiguration:nil
	                                       completionHandler:^(NSImage *image, NSError *) {
		                                       auto *rep = [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation];
		                                       [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(file.c_str()) atomically:YES];
		                                       written = true;
	                                       }];
	for (int i = 0; i < 100 && !written; ++i) pump(0.05, eachRound);
}

void saveTo(const std::filesystem::path &file) { // the panel isn't shown: it answers at once
	target = file.empty() ? nil : [NSURL fileURLWithPath:@(file.c_str())];
	static const bool replaced = [] {
		auto replace = [](SEL name, id block) {
			method_setImplementation(class_getInstanceMethod([NSSavePanel class], name), imp_implementationWithBlock(block));
		};
		replace(@selector(beginWithCompletionHandler:), ^(NSSavePanel *, void (^done)(NSModalResponse)) { done(target ? NSModalResponseOK : NSModalResponseCancel); });
		replace(@selector(URL), ^NSURL *(NSSavePanel *) { return target; });
		return true;
	}();
	(void)replaced;
}

} // namespace testwindow
