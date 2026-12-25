// Windows: the window at another display scale, changed while it is open and set from the start. The page keeps its size in
// CSS pixels, and the host's sizes are in real ones.
// breadboard-scale-test <Breadboard.clap> <picture.png>
#include "TestHost.h"
#include "TestWindow.h"

#include <DisplayScale.h> // the plugin repo's

#include <cstdlib>

int main(int argc, char **argv) {
	CHECK(argc == 3);
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	testwindow::start();
	TestHost h(argv[1], "synth");
	auto *gui = (const clap_plugin_gui *)h.plugin->get_extension(h.plugin, CLAP_EXT_GUI);
	clap_window parent{};
	testwindow::Web web = nullptr;
	uint32_t w = 0, height = 0;
	auto resize = [&](uint32_t toW, uint32_t toH) {
		CHECK(gui->adjust_size(h.plugin, &toW, &toH));
		SetWindowPos(HWND(parent.win32), nullptr, 0, 0, int(toW), int(toH), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		CHECK(gui->set_size(h.plugin, toW, toH));
		w = toW, height = toH;
	};
	auto none = [] {};
	auto run = [&](double seconds) {
		for (int i = 0; i < seconds * 10; ++i) {
			testwindow::pump(0.1, none);
			h.idle();
			if (h.askedWidth) resize(std::exchange(h.askedWidth, 0), h.askedHeight);
		}
	};
	auto open = [&] {
		CHECK(gui->create(h.plugin, CLAP_WINDOW_API_WIN32, false) && gui->get_size(h.plugin, &w, &height));
		parent = testwindow::open(w, height);
		CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
		web = testwindow::find(parent);
	};
	auto check = [&](const char *when, uint32_t wantW, uint32_t wantH, const std::string &page) {
		std::string got;
		for (int i = 0; i < 100; ++i) {
			run(0.1);
			got = testwindow::js(web, "document.readyState === 'complete' ? [innerWidth, innerHeight, devicePixelRatio].join() : ''", none);
			if (got == page) break;
		}
		std::fprintf(stderr, "%s: window %ux%u, page %s\n", when, w, height, got.c_str());
		CHECK(w == wantW && height == wantH, "%s", when);
		CHECK(got == page, "%s: wanted %s", when, page.c_str());
	};
	CHECK(setDisplayScale(100));
	open();
	check("100 %", 980, 640, "980,640,1");
	CHECK(setDisplayScale(150));
	check("changed to 150 %", 1470, 960, "980,640,1.5");
	resize(300, 300);
	check("smallest", 960, 600, "640,400,1.5");
	resize(1470, 960);
	run(0.5);
	testwindow::picture(web, argv[2], none);
	gui->destroy(h.plugin);
	testwindow::close(parent);
	run(0.3);
	open();
	check("opened at 150 %", 1470, 960, "980,640,1.5");
	gui->destroy(h.plugin);
	testwindow::close(parent);
	run(0.3);
	// a host that takes the window's scale for another one: the window's own counts
	CHECK(gui->create(h.plugin, CLAP_WINDOW_API_WIN32, false) && gui->set_scale(h.plugin, 1) && gui->get_size(h.plugin, &w, &height));
	CHECK(w == 980 && height == 640);
	parent = testwindow::open(w, height);
	CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
	web = testwindow::find(parent);
	check("told 100 %, is 150 %", 1470, 960, "980,640,1.5");
	CHECK(setDisplayScale(100));
	check("back to 100 %", 980, 640, "980,640,1");
	gui->destroy(h.plugin);
	std::puts("ok");
	std::fflush(stdout);
	std::_Exit(0);
}
