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

			// the project keeps the agent's interface, and publishing takes it along
			TestHost again(argv[1], kind);
			CHECK(again.load(h.save()));
			gui = (const clap_plugin_gui *)again.plugin->get_extension(again.plugin, CLAP_EXT_GUI);
			CHECK(gui->create(again.plugin, CLAP_WINDOW_API_COCOA, false) && gui->set_parent(again.plugin, &parent));
			web = findWeb(window.contentView);
			WKWebView *host = nil;
			auto wait = [&](const char *what, const std::function<bool()> &ok) {
				for (int i = 0; i < 200 && !ok(); ++i) again.idle(), pump(0.05);
				CHECK(ok(), "%s | %s", what, (js(web, "document.getElementById('publish-message').textContent") + (host ? js(host, "asked + ' ' + frame.contentDocument.documentElement.outerHTML.length") : "")).c_str());
			};
			wait("the interface is restored", [&] { return js(web, "document.body.dataset.view + document.querySelectorAll('#custom iframe').length") == "custom1"; });
			CHECK(js(web, "document.querySelector('meta[name=token]') === null") == "1", "the page keeps its secret");
			click("#publish-button");
			js(web, "for (const [name, value] of [['name', 'Beep'], ['author', 'Tester']]) { const f = document.querySelector(`#publish [name=${name}]`); "
			        "f.value = value; f.dispatchEvent(new Event('input', {bubbles: true})) }; 0");
			CHECK(js(web, "document.getElementById('publish-page').hidden") == "0", "says that the interface goes along");
			std::filesystem::create_directories(home);
			stubSavePanel();
			saveTo = [NSURL fileURLWithPath:@((home + "/custom.wclap.tar.gz").c_str())];
			click("[data-publish=export]");
			wait("published", [&] { return std::filesystem::exists(home + "/custom.wclap.tar.gz"); });
			pump(0.3);
			CHECK(std::system(("cd '" + home + "' && tar xzf custom.wclap.tar.gz").c_str()) == 0);

			// the published page, with a plugin that answers as the adapter does: half way up, then what the page sets
			NSString *page = [NSString stringWithContentsOfFile:@((home + "/index.html").c_str()) encoding:NSUTF8StringEncoding error:nil];
			CHECK(page.length > 0, "the bundle has the page");
			NSData *quoted = [NSJSONSerialization dataWithJSONObject:@[ page ] options:0 error:nil];
			NSString *literal = [[[NSString alloc] initWithData:quoted encoding:NSUTF8StringEncoding] stringByReplacingOccurrencesOfString:@"</" withString:@"<\\/"];
			host = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 640, 400)];
			[window.contentView addSubview:host];
			[host loadHTMLString:[NSString stringWithFormat:@"<iframe width=600 height=380></iframe><script>const page = %@[0]; const got = []; let asked = 0;"
			                                                 "const id = JSON.parse(/BREADBOARD_DESCRIPTION = (.*?\\});/s.exec(page)[1]).params.find(p => p.label === 'Level').id;"
			                                                 "const frame = document.querySelector('iframe'); addEventListener('message', ({data}) => {"
			                                                 "const d = new DataView(data);"
			                                                 "if (d.getUint8(0) === 12) { const b = new ArrayBuffer(24 + 4 * 2048), s = new DataView(b); s.setUint8(0, 12); s.setUint8(1, 2); s.setUint32(4, 2048, true); s.setFloat64(8, 48000, true);"
			                                                 "s.setFloat32(16, 0.5, true); s.setFloat32(20, 0.5, true); for (let i = 0; i < 2048; ++i) s.setFloat32(24 + 4 * i, 0.5 * Math.sin(2 * Math.PI * 64 * i / 2048), true); return frame.contentWindow.postMessage(b, '*') }"
			                                                 "if (data.byteLength > 1) return got.push(d.getUint8(0) + ':' + (data.byteLength >= 5 ? d.getUint32(1, true) === id : ''));"
			                                                 "++asked; const b = new ArrayBuffer(44), s = new DataView(b); s.setUint8(0, 1); s.setUint16(2, 1, true); s.setUint32(24, id, true); s.setFloat64(28, 0.25, true);"
			                                                 "frame.contentWindow.postMessage(b, '*') }); frame.srcdoc = '<script>requestAnimationFrame = (f) => setTimeout(() => f(0), 16)<\\/script>' + page</script>", literal]
			             baseURL:nil];
			wait("the published page asks its plugin", [&] { return js(host, "asked > 0 && frame.contentDocument.querySelector('input')?.value") == "0.25"; });
			CHECK(js(host, "frame.contentDocument.querySelector('input').value") == "0.25", "and shows its value: %s", js(host, "frame.contentDocument.querySelector('input')?.value").c_str());
			wait("it hears its plugin", [&] { return js(host, "{let heard = ''; frame.contentWindow.plugin.onState(s => { heard = s.wave ? [s.wave.length, s.levels[0], s.spectrum.indexOf(Math.max(...s.spectrum)), Math.round(Math.max(...s.spectrum)), s.sampleRate].join() : '' })(); heard}") == "2048,0.5,64,-6,48000"; });
			CHECK(js(host, "frame.contentDocument.getElementById('scope').hidden") == "0", "and draws it");
			js(host, "{const s = frame.contentDocument.querySelector('input'); s.onpointerdown(); s.value = 0.75; s.oninput(); s.onpointerup()}; 0");
			wait("and turns it", [&] { return js(host, "got.length") == "3"; });
			CHECK(js(host, "got.every(g => g.endsWith(':true'))") == "1", "%s", js(host, "got.join()").c_str());

			gui->destroy(again.plugin);
			h.stop();
			std::error_code ec;
			std::filesystem::remove_all(home, ec);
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
		CHECK(std::system(("cd '" + home + "' && tar xzf saved.wclap.tar.gz && grep -q breadboard.test-author.test-one module.wasm && grep -q wclap_thread_attach module.wasm && "
		                                    "grep -q 'Licence: MIT' LICENSE && grep -q 'Mani Weber' LICENSE").c_str()) == 0);
		CHECK(js(web, "document.querySelector('.cm-content').textContent.includes('declare author \"Tést Author\";')") == "1", "the code says who made it");
		CHECK(std::system(("cd '" + home + "' && test ! -e index.html").c_str()) == 0, "generic: no page");

		// the live view, then an interface of its own in the published plugin
		if (kind == "midi") {
			CHECK(js(web, "document.getElementById('visual').hidden") == "1");
		} else {
			auto drawn = [&] { return js(web, "{const c = document.getElementById('scope'); c.width > 0 && c.getContext('2d').getImageData(0, 0, c.width, c.height).data.some(v => v)}") == "1"; };
			for (const char *visual : {"wave", "spectrum"}) {
				js(web, std::string("{const v = document.getElementById('visual'); v.value = '") + visual + "'; v.dispatchEvent(new Event('change'))}; document.getElementById('publish').close(); 0");
				if (keys) h.note(57, true);
				waitFor("the live view draws", drawn);
				pump(0.3);
				snapshot(std::string("-") + visual);
			}
			if (keys) h.note(57, false);
		}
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
