// The whole path in a real window: the page compiles in WebKit, the result plays, errors keep the last patch running.
// The window is never shown and no audio device is opened.
// breadboard-editor-test <Breadboard.clap> <synth|fx|midi|app> <snapshot.png> <bun> <upload-server.ts>
// breadboard-editor-test <Breadboard.clap> mcp <bun> <mcp.test.ts>: opens a synth and runs the agent test against it
#include "TestHost.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#import <objc/runtime.h>

#include <filesystem>
#include <functional>
#include <unistd.h>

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

// answers the save panel without showing it
static NSURL *saveTo = nil;
static void stubSavePanel() {
	auto replace = [](SEL name, id block) {
		method_setImplementation(class_getInstanceMethod([NSSavePanel class], name), imp_implementationWithBlock(block));
	};
	replace(@selector(beginWithCompletionHandler:), ^(NSSavePanel *, void (^done)(NSModalResponse)) { done(saveTo ? NSModalResponseOK : NSModalResponseCancel); });
	replace(@selector(URL), ^NSURL *(NSSavePanel *) { return saveTo; });
}

int main(int argc, char **argv) {
	@autoreleasepool {
		const bool mcp = argc == 5 && !std::strcmp(argv[2], "mcp");
		CHECK(argc == 6 || mcp);
		const std::string kind = mcp ? "synth" : argv[2];
		const bool keys = kind != "fx", sound = kind != "midi";
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
		countAudioAllocations();

		const auto home = std::string(NSTemporaryDirectory().UTF8String) + "breadboard-test-" + std::to_string(getpid());
		setenv("PLUGINCIRCUIT_HOME", home.c_str(), 1); // not the user's settings
		NSTask *server = nil;
		if (!mcp && !getenv("PLUGINCIRCUIT_API")) {
			server = [NSTask new];
			server.executableURL = [NSURL fileURLWithPath:@(argv[4])];
			server.arguments = @[ @(argv[5]) ];
			NSPipe *pipe = [NSPipe pipe];
			server.standardOutput = pipe;
			server.standardInput = [NSPipe pipe];
			CHECK([server launchAndReturnError:nil]);
			const int port = [[NSString alloc] initWithData:pipe.fileHandleForReading.availableData encoding:NSUTF8StringEncoding].intValue;
			CHECK(port > 0);
			setenv("PLUGINCIRCUIT_API", ("http://127.0.0.1:" + std::to_string(port)).c_str(), 1);
		}

		TestHost h(argv[1], kind);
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

		auto click = [&](const std::string &selector) { js(web, "document.querySelector('" + selector + "').click(); 0"); };
		auto soundOrNotes = [&](size_t from) { return sound ? peak(h.since(from)) > 0.005 : !h.takeSent().empty(); };

		auto snapshot = [&](const std::string &suffix) {
			const std::string file = std::string(argv[3]).insert(std::strlen(argv[3]) - 4, suffix);
			__block bool written = false;
			[web takeSnapshotWithConfiguration:nil
			                 completionHandler:^(NSImage *image, NSError *) {
				                 auto *rep = [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation];
				                 [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(file.c_str()) atomically:YES];
				                 written = true;
			                 }];
			for (int i = 0; i < 100 && !written; ++i) pump(0.05);
		};

		// the first question
		waitFor("the chooser", [&] { return js(web, "document.getElementById('start').open") == "1"; });
		pump(0.3);
		if (!mcp) snapshot("-start");
		CHECK(text("patch").empty(), "nothing runs before the choice");
		CHECK(js(web, "document.querySelectorAll('#start [data-kind]:enabled').length") == (kind == "app" ? "3" : "1"));
		const std::string choice = kind == "fx" ? "effect" : kind == "app" ? "midi" : kind;
		click("#start [data-kind=" + choice + "]");
		const std::string first = kind == "fx" ? "Dub Echo" : kind == "synth" ? "Ladder Synth" : "Arp";
		const std::string second = kind == "fx" ? "Tremolo" : kind == "midi" ? "Chord" : "Pluck";
		h.playing = kind == "midi";
		waitFor("first patch plays", [&] { return text("patch") == first; });
		if (mcp) {
			// what the agent is told the user does
			js(web, "{const s = [...document.querySelectorAll('.control')].find(c => c.textContent.includes('Cutoff')).querySelector('input'); "
			        "s.value = s.max; s.dispatchEvent(new Event('input')); s.dispatchEvent(new Event('change'))}; 0");
			js(web, "{const c = document.querySelector('.cm-content'); c.focus(); const press = (key, keyCode, metaKey, shiftKey) => "
			        "c.dispatchEvent(new KeyboardEvent('keydown', {key, keyCode, metaKey, shiftKey, bubbles: true, cancelable: true})); "
			        "press('ArrowUp', 38, true, false); press('ArrowDown', 40, false, false); press('ArrowRight', 39, true, true)}; 0");
			pump(0.3);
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
		auto from = h.position();
		if (keys) h.note(57, true);
		pump(0.5);
		h.record(9600);
		CHECK(soundOrNotes(from), "sound from %s", first.c_str());
		CHECK(h.paramNamed(kind == "fx" ? "Feedback" : kind == "synth" ? "Cutoff" : "Length") >= 0, "its controls are DAW parameters");

		// turning a control tells the DAW
		js(web, "{const s = document.querySelector('.control input'); s.value = s.max; s.dispatchEvent(new Event('input')); "
		        "s.dispatchEvent(new Event('change'))}; 0");
		waitFor("a turned control reaches the DAW", [&] { return h.valuesOut > 0 && h.gestures == 1; });

		choose(second.c_str());
		waitFor("second patch swapped in", [&] { return text("patch") == second; });
		from = h.position();
		h.takeSent();
		if (keys) h.note(60, true);
		h.record(9600);
		CHECK(soundOrNotes(from), "sound from %s", second.c_str());

		if (kind == "app") { // the same window turns into an effect; its input is the keys
			click("#new");
			click("#start [data-kind=effect]");
			waitFor("an effect in the same window", [&] { return text("patch") == "Dub Echo"; });
			from = h.position();
			h.note(62, true);
			h.record(9600);
			CHECK(peak(h.since(from)) > 0.005);
			choose(second.c_str());
			waitFor("and back", [&] { return text("patch") == second; });
		}

		// the instructions for an agent, with the user's clipboard left alone
		js(web, "window.copies = []; document.execCommand = (what) => (window.copies.push(what + ':' + document.activeElement.value), true); 0");
		click("#agents");
		if (kind == "app") snapshot("-connect");
		click("#connect [data-copy=instructions]");
		const auto copied = js(web, "window.copies[0]");
		CHECK(copied.rfind("copy:Connect to Breadboard", 0) == 0 && copied.find("breadboard-mcp' guide") != std::string::npos, "%s", copied.c_str());
		js(web, "delete document.execCommand; document.querySelector('#connect details').open = true; 0");
		if (kind == "app") snapshot("-connect-details");
		js(web, "document.getElementById('connect').close(); 0");

		// save it as a file, then upload it
		stubSavePanel();
		auto fill = [&](const char *name, const char *value) {
			js(web, std::string("document.querySelector('#publish [name=") + name + "]').value = '" + value + "'; 0");
		};
		auto message = [&] { return text("publish-message"); };
		click("#publish-button");
		click("[data-publish=export]");
		CHECK(message() == "Fill in the author", "%s", message().c_str());
		fill("name", "Test \"One\"");
		fill("author", "Tést Author");
		fill("description", "Made by a test");
		fill("license", "MIT");
		saveTo = [NSURL fileURLWithPath:@((home + "/saved.wclap.tar.gz").c_str())];
		click("[data-publish=export]");
		waitFor("saved as a file", [&] { return message().rfind("Saved to ", 0) == 0; });
		CHECK(std::system(("cd '" + home + "' && tar xzf saved.wclap.tar.gz && grep -q breadboard.test-author.test-one module.wasm && "
		                                    "grep -q 'Licence: MIT' LICENSE").c_str()) == 0);
		CHECK(js(web, "document.querySelector('.cm-content').textContent.includes('declare author \"Tést Author\";')") == "1", "the code says who made it");
		saveTo = nil;
		click("[data-publish=export]");
		waitFor("cancelled", [&] { return message().empty(); });

		fill("user", "breadboard-test");
		click("[data-publish=upload]");
		CHECK(message() == "Confirm that you may publish this", "%s", message().c_str());
		click("#publish [name=rights]");
		click("[data-publish=upload]");
		waitFor("uploaded", [&] { return message() == "It\'s in the catalog"; });
		snapshot("-publish");
		if (server) {
			fill("user", "someone");
			click("[data-publish=upload]");
			waitFor("a refusal is shown", [&] { return message().find("already published by another") != std::string::npos; });
			[server terminate];
			[server waitUntilExit];
			click("[data-publish=upload]");
			waitFor("no server is reported", [&] { return message().rfind("Plugin Circuit doesn\'t answer at ", 0) == 0; });
		}
		js(web, "document.getElementById('publish').close(); 0");
		waitFor("the renamed patch runs", [&] { return text("patch") == "Test One"; });

		// typing a mistake: reported, and the last patch plays on
		js(web, "document.querySelector('.cm-content').focus(); document.execCommand('insertText', false, 'oops ((')");
		waitFor("the mistake is reported", [&] { return js(web, "document.getElementById('error').hidden") == "0"; });
		std::fprintf(stderr, "error shown: %s\n", text("error").c_str());
		from = h.position();
		h.takeSent();
		if (keys) h.note(64, true);
		h.record(9600);
		CHECK(text("patch") == "Test One" && soundOrNotes(from), "%s plays on", second.c_str());

		snapshot("");

		// the window closes and opens again: the unfinished code is still there
		gui->destroy(h.plugin);
		CHECK(peak(h.record(4800)) >= 0);
		CHECK(gui->create(h.plugin, CLAP_WINDOW_API_COCOA, false) && gui->set_parent(h.plugin, &parent));
		web = findWeb(window.contentView);
		waitFor("the code survives closing the window",
		        [&] { return js(web, "document.querySelector('.cm-content')?.textContent.includes('oops')") == "1"; });
		CHECK(js(web, "document.getElementById('start').open") == "0", "no question when there is code");
		gui->destroy(h.plugin);
		if (kind == "app") { // started again: it asks, and the last patch can go on
			TestHost again(argv[1], kind);
			CHECK(again.load(h.save()));
			gui = (const clap_plugin_gui *)again.plugin->get_extension(again.plugin, CLAP_EXT_GUI);
			CHECK(gui->create(again.plugin, CLAP_WINDOW_API_COCOA, false) && gui->set_parent(again.plugin, &parent));
			web = findWeb(window.contentView);
			waitFor("the app asks again", [&] { return js(web, "document.getElementById('start').open") == "1"; });
			CHECK(text("start-cancel") == "Continue with Test One", "%s", text("start-cancel").c_str());
			click("#start-cancel");
			waitFor("and goes on", [&] { return js(web, "document.getElementById('start').open") == "0" && text("patch") == "Test One"; });
			gui->destroy(again.plugin);
		}
		h.stop();
		std::error_code ec;
		std::filesystem::remove_all(home, ec);
		checkAudioAllocations();
		std::puts("ok");
		std::fflush(stdout);
		std::_Exit(0);
	}
}
