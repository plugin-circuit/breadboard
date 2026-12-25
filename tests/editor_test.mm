// The whole path in a real window: the page compiles in WebKit, the result plays, errors keep the last patch running.
// breadboard-editor-test <Breadboard.clap> <synth|fx> <snapshot.png>
// breadboard-editor-test <Breadboard.clap> mcp <bun> <mcp.test.ts>: opens a synth and runs the agent test against it
#include "TestHost.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <functional>

static WKWebView *findWeb(NSView *view) {
	if ([view isKindOfClass:[WKWebView class]]) return (WKWebView *)view;
	for (NSView *child in view.subviews)
		if (WKWebView *found = findWeb(child)) return found;
	return nil;
}
static void pump(double seconds) {
	[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}
static std::string js(WKWebView *web, const std::string &code) {
	__block std::string result;
	__block bool done = false;
	[web evaluateJavaScript:@(code.c_str())
	      completionHandler:^(id value, NSError *error) {
		      result = error ? std::string("JS error: ") + error.description.UTF8String : value ? [[value description] UTF8String] : "";
		      done = true;
	      }];
	for (int i = 0; i < 500 && !done; ++i) pump(0.01);
	return done ? result : "JS timed out";
}

int main(int argc, char **argv) {
	@autoreleasepool {
		const bool mcp = argc == 5 && !std::strcmp(argv[2], "mcp");
		CHECK(argc == 4 || mcp);
		const bool synth = mcp || !std::strcmp(argv[2], "synth");
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		countAudioAllocations();

		TestHost h(argv[1], synth);
		h.input = 0.25f;
		h.start();
		auto *gui = (const clap_plugin_gui *)h.plugin->get_extension(h.plugin, CLAP_EXT_GUI);
		uint32_t width = 0, height = 0;
		CHECK(gui->create(h.plugin, CLAP_WINDOW_API_COCOA, false) && gui->get_size(h.plugin, &width, &height));
		NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, width, height)
		                                               styleMask:NSWindowStyleMaskTitled
		                                                 backing:NSBackingStoreBuffered
		                                                   defer:NO];
		window.releasedWhenClosed = NO;
		clap_window parent{CLAP_WINDOW_API_COCOA, {(__bridge void *)window.contentView}};
		CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
		window.level = NSFloatingWindowLevel; // WebKit draws nothing in a covered window
		[window orderFrontRegardless];
		WKWebView *web = findWeb(window.contentView);
		CHECK(web);

		auto text = [&](const char *id) { return js(web, std::string("document.getElementById('") + id + "')?.textContent"); };
		auto waitFor = [&](const char *what, const std::function<bool()> &ok) {
			const auto t0 = std::chrono::steady_clock::now();
			for (int i = 0; i < 200; ++i) {
				h.idle();
				if (ok()) {
					std::fprintf(stderr, "%s: %.0f ms\n", what, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
					return;
				}
				pump(0.05);
			}
			CHECK(false, "%s | status: %s | error: %s", what, text("status").c_str(), text("error").c_str());
		};
		auto choose = [&](const char *name) {
			js(web, std::string("{const m = document.getElementById('examples'); m.value = '") + name + "'; m.dispatchEvent(new Event('change'))}; 0");
		};

		const std::string first = synth ? "Ladder Synth" : "Dub Echo", second = synth ? "Pluck" : "Tremolo";
		waitFor("first patch plays", [&] { return text("patch") == first; });
		if (mcp) {
			NSTask *task = [NSTask new];
			task.executableURL = [NSURL fileURLWithPath:@(argv[3])];
			task.arguments = @[ @(argv[4]), @((std::string(argv[1]) + "/Contents/MacOS/breadboard-mcp").c_str()) ];
			CHECK([task launchAndReturnError:nil]);
			while (task.running) {
				h.idle();
				pump(0.02);
			}
			CHECK(task.terminationStatus == 0);
			CHECK(h.gestures > 0 && h.valuesOut > 0, "the DAW hears of the agent's control change");
			gui->destroy(h.plugin);
			h.stop();
			checkAudioAllocations();
			std::fprintf(stderr, "ok\n");
			std::_Exit(0);
		}
		if (synth) h.note(57, true);
		pump(0.5);
		CHECK(peak(h.record(9600)) > 0.01, "sound from %s", first.c_str());
		CHECK(h.paramNamed(synth ? "Cutoff" : "Feedback") >= 0, "its controls are DAW parameters");

		// turning a control tells the DAW
		js(web, "{const s = document.querySelector('.control input'); s.value = s.max; s.dispatchEvent(new Event('input')); "
		        "s.dispatchEvent(new Event('change'))}; 0");
		waitFor("a turned control reaches the DAW", [&] { return h.valuesOut > 0 && h.gestures == 1; });

		choose(second.c_str());
		waitFor("second patch swapped in", [&] { return text("patch") == second; });
		auto from = h.position();
		if (synth) h.note(60, true);
		h.record(9600);
		CHECK(peak(h.since(from)) > 0.005, "sound from %s", second.c_str());

		// typing a mistake: reported, and the last patch plays on
		js(web, "document.querySelector('.cm-content').focus(); document.execCommand('insertText', false, 'oops ((')");
		waitFor("the mistake is reported", [&] { return js(web, "document.getElementById('error').hidden") == "0"; });
		std::fprintf(stderr, "error shown: %s\n", text("error").c_str());
		from = h.position();
		if (synth) h.note(64, true);
		h.record(9600);
		CHECK(text("patch") == second && peak(h.since(from)) > 0.005, "%s plays on", second.c_str());

		__block bool written = false;
		[web takeSnapshotWithConfiguration:nil
		                 completionHandler:^(NSImage *image, NSError *) {
			                 auto *rep = [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation];
			                 [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(argv[3]) atomically:YES];
			                 written = true;
		                 }];
		for (int i = 0; i < 100 && !written; ++i) pump(0.05);

		// the window closes and opens again: the unfinished code is still there
		gui->destroy(h.plugin);
		CHECK(peak(h.record(4800)) >= 0);
		CHECK(gui->create(h.plugin, CLAP_WINDOW_API_COCOA, false) && gui->set_parent(h.plugin, &parent));
		web = findWeb(window.contentView);
		waitFor("the code survives closing the window",
		        [&] { return js(web, "document.querySelector('.cm-content')?.textContent.includes('oops')") == "1"; });
		gui->destroy(h.plugin);
		h.stop();
		checkAudioAllocations();
		std::puts("ok");
		std::fflush(stdout);
		std::_Exit(0);
	}
}
