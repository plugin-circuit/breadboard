// The whole path in a real window: the page compiles in the system's webview, the result plays, errors keep the last patch
// running. No audio device is opened.
// breadboard-editor-test <Breadboard.clap> <synth|fx|midi|app> <snapshot.png> <bun> <upload-server.ts>
// breadboard-editor-test <Breadboard.clap> mcp <bun> <mcp.test.ts>: opens a synth and runs the agent test against it
#include "Process.h"
#include "TestHost.h"
#include "TestWindow.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>

namespace fs = std::filesystem;

static void setVariable(const char *name, const std::string &value) {
#if defined(_WIN32)
	_putenv_s(name, value.c_str());
#else
	setenv(name, value.c_str(), 1);
#endif
}
static std::string contents(const fs::path &file) {
	std::ifstream in(file, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), {}};
}
static bool unpack(const fs::path &bundle) {
	fs::current_path(bundle.parent_path());
	return std::system(("tar xzf " + bundle.filename().string()).c_str()) == 0;
}
static std::string helperOf(const std::string &plugin) {
#if defined(__APPLE__)
	return plugin + "/Contents/MacOS/breadboard-mcp";
#elif defined(_WIN32)
	return (fs::path(plugin).parent_path() / "Breadboard.resources" / "breadboard-mcp.exe").string();
#else
	return (fs::path(plugin).parent_path() / "Breadboard.resources" / "breadboard-mcp").string();
#endif
}

static const char *const kWindowApi =
#if defined(__APPLE__)
	CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
	CLAP_WINDOW_API_WIN32;
#else
	CLAP_WINDOW_API_X11;
#endif

int main(int argc, char **argv) {
	const bool mcp = argc == 5 && !std::strcmp(argv[2], "mcp");
	CHECK(argc == 6 || mcp);
	const std::string kind = mcp ? "synth" : argv[2];
	const bool keys = kind != "fx", sound = kind != "midi";
	testwindow::start();
	countAudioAllocations();

	const auto home = fs::canonical(fs::temp_directory_path()) / ("breadboard-test-" + kind + (mcp ? "-mcp-" : "-") + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	setVariable("PLUGINCIRCUIT_HOME", home.string()); // not the user's settings
	std::unique_ptr<Process> server;
	if (!mcp && !getenv("PLUGINCIRCUIT_API")) {
		server = std::make_unique<Process>(std::vector<std::string>{argv[4], argv[5]}, true);
		CHECK(server->started());
		const int port = std::atoi(server->readLine().c_str());
		CHECK(port > 0);
		setVariable("PLUGINCIRCUIT_API", "http://127.0.0.1:" + std::to_string(port));
	}

	TestHost h(argv[1], kind);
	h.input = 0.25f;
	h.start();
	auto *gui = (const clap_plugin_gui *)h.plugin->get_extension(h.plugin, CLAP_EXT_GUI);
	uint32_t width = 0, height = 0;
	CHECK(gui->create(h.plugin, kWindowApi, false) && gui->get_size(h.plugin, &width, &height));
	const clap_window parent = testwindow::open(width, height);
	CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
	auto web = testwindow::find(parent);
	CHECK(web);
	auto hostTimers = [] { TestHost::runTimers(); };
	auto pump = [&](double seconds) { testwindow::pump(seconds, hostTimers); };
	auto js = [&](testwindow::Web page, const std::string &code) { return testwindow::js(page, code, hostTimers); };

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
		CHECK(false, "%s | status: %s | error: %s | publish: %s", what, text("status").c_str(), text("error").c_str(), text("publish-message").c_str());
	};
	auto choose = [&](const char *name) {
		js(web, std::string("{const m = document.getElementById('examples'); m.value = '") + name + "'; m.dispatchEvent(new Event('change'))}; 0");
	};

	auto click = [&](const std::string &selector) { js(web, "document.querySelector('" + selector + "').click(); 0"); };
	auto soundOrNotes = [&](size_t from) { return sound ? peak(h.since(from)) > 0.005 : !h.takeSent().empty(); };

	auto snapshot = [&](const std::string &suffix) {
		const std::string file = std::string(argv[3]).insert(std::strlen(argv[3]) - 4, suffix);
		testwindow::picture(web, file, hostTimers);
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
	CHECK(js(web, "document.getElementById('editor').offsetHeight + document.getElementById('graphics').offsetHeight") == "0", "no code until it is asked for");
	if (!mcp) snapshot("-overview");
	click("[data-panel=sound]");
	CHECK(js(web, "document.getElementById('editor').offsetHeight > 0") == "1");
	pump(0.2);
	if (mcp) {
		// what the agent is told the user does
		js(web, "{const s = [...document.querySelectorAll('.control')].find(c => c.textContent.includes('Cutoff')).querySelector('input'); "
		        "s.value = s.max; s.dispatchEvent(new Event('input')); s.dispatchEvent(new Event('change'))}; 0");
		js(web, "{const c = document.querySelector('.cm-content'); c.focus(); const mac = /Mac/.test(navigator.platform); const press = (key, keyCode, mod, shiftKey) => "
		        "c.dispatchEvent(new KeyboardEvent('keydown', {key, keyCode, metaKey: mod && mac, ctrlKey: mod && !mac, shiftKey, bubbles: true, cancelable: true})); "
		        "press('Home', 36, true, false); press('ArrowDown', 40, false, false); press('End', 35, false, true)}; 0");
		pump(0.3);
		Process task({argv[3], argv[4], helperOf(argv[1])}, false);
		CHECK(task.started());
		while (task.running()) {
			h.idle();
			pump(0.02);
		}
		CHECK(task.status == 0);
		CHECK(h.gestures > 0 && h.valuesOut > 0, "the DAW hears of the agent's control change");
		gui->destroy(h.plugin);

		// the project keeps the agent's interface, and publishing takes it along
		TestHost again(argv[1], kind);
		CHECK(again.load(h.save()));
		gui = (const clap_plugin_gui *)again.plugin->get_extension(again.plugin, CLAP_EXT_GUI);
		CHECK(gui->create(again.plugin, kWindowApi, false) && gui->set_parent(again.plugin, &parent));
		web = testwindow::find(parent);
		testwindow::Web host = nullptr;
		auto wait = [&](const char *what, const std::function<bool()> &ok) {
			for (int i = 0; i < 200 && !ok(); ++i) again.idle(), pump(0.05);
			CHECK(ok(), "%s | %s", what, (js(web, "document.getElementById('publish-message').textContent") + (host ? js(host, "asked + ' ' + frame.contentDocument.documentElement.outerHTML.length") : "")).c_str());
		};
		wait("the interface is restored", [&] { return js(web, "document.body.dataset.view + document.querySelectorAll('#custom iframe').length") == "custom1"; });
		CHECK(js(web, "document.querySelector('meta[name=token]') === null") == "1", "the page keeps its secret");
		std::vector<std::string> pages; // both before either is shown: on Windows our scripts could then land in the shown one
		for (const char *shape : {"own", "square"}) { // the agent's page, then our sliders in a shape
			const bool own = !std::strcmp(shape, "own");
			if (!own) {
				js(web, "document.getElementById('publish').close(); document.querySelector('.tabs [data-view=generic]').click(); "
				        "for (const [id, value] of [['visual', 'wave'], ['shape', 'square']]) { const s = document.getElementById(id); s.value = value; s.dispatchEvent(new Event('change')) }; 0");
			}
			click("#publish-button");
			js(web, "for (const [name, value] of [['name', 'Beep'], ['author', 'Tester']]) { const f = document.querySelector(`#publish [name=${name}]`); "
			        "f.value = value; f.dispatchEvent(new Event('input', {bubbles: true})) }; 0");
			CHECK(js(web, "document.getElementById('publish-page').hidden") == "0", "says that the interface goes along");
			fs::create_directories(home);
			testwindow::saveTo(home / (std::string(shape) + ".wclap.tar.gz"));
			click("[data-publish=export]");
			wait("published", [&] { return fs::exists(home / (std::string(shape) + ".wclap.tar.gz")); });
			pump(0.3);
			CHECK(unpack(home / (std::string(shape) + ".wclap.tar.gz")));

			pages.push_back(contents(home / "index.html"));
			CHECK(!pages.back().empty(), "the bundle has the page");
			CHECK(own || pages.back().find("content=\"480x480\"") != std::string::npos, "it opens as a square");
		}
		for (const auto &page : pages) {
			// the published page, with a plugin that answers as the adapter does: half way up, then what the page sets
			std::string literal = "\""; // the page as a string in a script
			for (char c : page) {
				if (c == '"' || c == '\\') literal += '\\';
				if (c == '\n') literal += "\\n";
				else if (c == '\r') literal += "\\r";
				else if (c == '<') literal += "\\x3c";
				else literal += c;
			}
			literal += '"';
			host = testwindow::show(std::string()+"<iframe width=600 height=380></iframe><script>const page = " + literal +
				"; const got = []; let asked = 0;"
				"const id = JSON.parse(/BREADBOARD_DESCRIPTION = (.*?\\});/s.exec(page)[1]).params.find(p => p.label === 'Level').id;"
				"const frame = document.querySelector('iframe'); addEventListener('message', ({data}) => {"
				"const d = new DataView(data);"
				"if (d.getUint8(0) === 12) { const b = new ArrayBuffer(24 + 4 * 2048), s = new DataView(b); s.setUint8(0, 12); s.setUint8(1, 2); s.setUint32(4, 2048, true); s.setFloat64(8, 48000, true);"
				"s.setFloat32(16, 0.5, true); s.setFloat32(20, 0.5, true); for (let i = 0; i < 2048; ++i) s.setFloat32(24 + 4 * i, 0.5 * Math.sin(2 * Math.PI * 64 * i / 2048), true); return frame.contentWindow.postMessage(b, '*') }"
				"if (data.byteLength > 1) return got.push(d.getUint8(0) + ':' + (data.byteLength >= 5 ? d.getUint32(1, true) === id : ''));"
				"++asked; const b = new ArrayBuffer(44), s = new DataView(b); s.setUint8(0, 1); s.setUint16(2, 1, true); s.setUint32(24, id, true); s.setFloat64(28, 0.25, true);"
				"frame.contentWindow.postMessage(b, '*') }); frame.srcdoc = '<script>requestAnimationFrame = (f) => setTimeout(() => f(0), 16)<\\/script>' + page</script>", hostTimers);
			wait("the published page asks its plugin", [&] { return js(host, "asked > 0 && frame.contentDocument.querySelector('input')?.value") == "0.25"; });
			CHECK(js(host, "frame.contentDocument.querySelector('input').value") == "0.25", "and shows its value: %s", js(host, "frame.contentDocument.querySelector('input')?.value").c_str());
			wait("it hears its plugin", [&] { return js(host, "{let heard = ''; frame.contentWindow.plugin.onState(s => { heard = s.wave ? [s.wave.length, s.levels[0], s.spectrum.indexOf(Math.max(...s.spectrum)), Math.round(Math.max(...s.spectrum)), s.sampleRate].join() : '' })(); heard}") == "2048,0.5,64,-6,48000"; });
			CHECK(js(host, "frame.contentDocument.getElementById('scope').hidden") == "0", "and draws it");
			js(host, "{const s = frame.contentDocument.querySelector('input'); s.onpointerdown(); s.value = 0.75; s.oninput(); s.onpointerup()}; 0");
			wait("and turns it", [&] { return js(host, "got.length") == "3"; });
			CHECK(js(host, "got.every(g => g.endsWith(':true'))") == "1", "%s", js(host, "got.join()").c_str());
		}

		gui->destroy(again.plugin);
		h.stop();
		std::error_code ec;
	fs::current_path(home.parent_path(), ec);
		fs::remove_all(home, ec);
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
	CHECK(copied.rfind("copy:Connect to Breadboard", 0) == 0 && copied.find("breadboard-mcp") != std::string::npos && copied.find(" guide") != std::string::npos, "%s", copied.c_str());
	js(web, "delete document.execCommand; document.querySelector('#connect details').open = true; 0");
	if (kind == "app") snapshot("-connect-details");
	js(web, "document.getElementById('connect').close(); 0");

	// save it as a file, then upload it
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
	fs::create_directories(home);
	testwindow::saveTo(home / "saved.wclap.tar.gz");
	click("[data-publish=export]");
	waitFor("saved as a file", [&] { return message().rfind("Saved to ", 0) == 0; });
	CHECK(unpack(home / "saved.wclap.tar.gz"));
	const auto module = contents(home / "module.wasm"), licence = contents(home / "LICENSE");
	for (const char *part : {"breadboard.test-author.test-one", "wclap_thread_attach"}) CHECK(module.find(part) != std::string::npos, "%s", part);
	for (const char *part : {"Licence: MIT", "Mani Weber"}) CHECK(licence.find(part) != std::string::npos, "%s", part);
	CHECK(js(web, "document.querySelector('.cm-content').textContent.includes('declare author \"Tést Author\";')") == "1", "the code says who made it");
	CHECK(!fs::exists(home / "index.html"), "generic: no page");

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
	testwindow::saveTo({});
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
		server->kill();
		click("[data-publish=upload]");
		waitFor("no server is reported", [&] { return message().rfind("Plugin Circuit doesn\'t answer at ", 0) == 0; });
	}
	js(web, "document.getElementById('publish').close(); 0");
	waitFor("the renamed patch runs", [&] { return text("patch") == "Test One"; });

	// typing a mistake: reported, and the last patch plays on
	// with the caret in the code, as after a click: Chromium leaves it in the closed dialog
	js(web, "{const c = document.querySelector('.cm-content'); c.focus(); getSelection().collapse(c.firstChild, 0); document.execCommand('insertText', false, 'oops ((')}; 0");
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
	CHECK(gui->create(h.plugin, kWindowApi, false) && gui->set_parent(h.plugin, &parent));
	web = testwindow::find(parent);
	waitFor("the code survives closing the window",
	        [&] { return js(web, "document.querySelector('.cm-content')?.textContent.includes('oops')") == "1"; });
	CHECK(js(web, "document.getElementById('start').open") == "0", "no question when there is code");
	gui->destroy(h.plugin);
	if (kind == "app") { // started again: it asks, and the last patch can go on
		TestHost again(argv[1], kind);
		CHECK(again.load(h.save()));
		gui = (const clap_plugin_gui *)again.plugin->get_extension(again.plugin, CLAP_EXT_GUI);
		CHECK(gui->create(again.plugin, kWindowApi, false) && gui->set_parent(again.plugin, &parent));
		web = testwindow::find(parent);
		waitFor("the app asks again", [&] { return js(web, "document.getElementById('start').open") == "1"; });
		CHECK(text("start-cancel") == "Continue with Test One", "%s", text("start-cancel").c_str());
		click("#start-cancel");
		waitFor("and goes on", [&] { return js(web, "document.getElementById('start').open") == "0" && text("patch") == "Test One"; });
		gui->destroy(again.plugin);
	}
	{ // a host that destroys its window, and ours in it, long before it tells the plugin
		gui = (const clap_plugin_gui *)h.plugin->get_extension(h.plugin, CLAP_EXT_GUI);
		CHECK(gui->create(h.plugin, kWindowApi, false) && gui->set_parent(h.plugin, &parent));
		pump(1);
		testwindow::close(parent);
		pump(0.3);
		gui->hide(h.plugin);
		gui->destroy(h.plugin);
		pump(0.3);
	}
	h.stop();
	std::error_code ec;
	fs::current_path(home.parent_path(), ec);
	fs::remove_all(home, ec);
	checkAudioAllocations();
	std::puts("ok");
	std::fflush(stdout);
	std::_Exit(0);
}
