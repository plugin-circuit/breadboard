// X11 with WebKitGTK. The host's event loop isn't GTK's, so its timer (clap.timer-support) runs ours: Plugin.cpp calls
// pump(). On Wayland desktops hosts embed plugins through XWayland, so this is all there is.
#include "Plugin.h" // before Page.h: that brings X11's macros, `None` among them

#include "Editor.h"
#include "Page.h"

#include <choc/gui/choc_MessageLoop.h>

#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <gtk/gtkx.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace breadboard {

namespace {

// X errors in here are ignored: a host may destroy its window, and ours in it, before it tells us, and GTK ends the whole
// process at an error nobody expects. At the end the server has done everything, so nothing of ours arrives after the
// host's next step.
struct Trap {
	GdkDisplay *const display = gdk_display_get_default();
	Trap() { gdk_x11_display_error_trap_push(display); }
	~Trap() {
		XSync(GDK_DISPLAY_XDISPLAY(display), False);
		gdk_x11_display_error_trap_pop_ignored(display);
	}
};

// If the host has destroyed the window, GTK mustn't hear of it: it would free what is ours to close.
bool exists(GtkWidget *plug) {
	GdkDisplay *display = gdk_display_get_default();
	GdkWindow *window = gtk_widget_get_window(plug);
	if (!window) return false;
	XWindowAttributes attributes;
	gdk_x11_display_error_trap_push(display);
	const bool found = XGetWindowAttributes(GDK_DISPLAY_XDISPLAY(display), GDK_WINDOW_XID(window), &attributes);
	gdk_x11_display_error_trap_pop_ignored(display);
	return found;
}

class LinuxEditor final : public Editor {
public:
	explicit LinuxEditor(Plugin &p) : plugin(p) {}
	~LinuxEditor() override {
		if (!gdk_display_get_default()) return; // no display: nothing was made
		const Trap trap;
		timer = {};
		plugin.releaseNotes();
		system.reset();
		if (web && view()) gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(view())), view());
		web.reset();
		if (window) gtk_widget_destroy(std::exchange(window, nullptr));
		pump(); // the window goes now, before the host closes its own
	}

	bool create() {
		gdk_set_allowed_backends("x11");
		if (!gtk_init_check(nullptr, nullptr) || !GDK_IS_X11_DISPLAY(gdk_display_get_default())) return false;
		web = makePage(plugin);
		if (!web) return false;
		const GdkRGBA background{0x0d / 255.0, 0x0b / 255.0, 0x10 / 255.0, 1};
		webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(view()), &background);
		window = gtk_offscreen_window_new(); // it loads here until the host names its parent
		gtk_window_set_default_size(GTK_WINDOW(window), int(width), int(height));
		gtk_container_add(GTK_CONTAINER(window), view());
		system = PageWindow::create(view());
		gtk_widget_show_all(window);
		timer = choc::messageloop::Timer(50, [this] {
			plugin.housekeeping();
			plugin.serveAgent();
			return true;
		});
		return true;
	}

	bool setParent(const clap_window *parent) override {
		if (!parent || std::strcmp(parent->api, CLAP_WINDOW_API_X11) != 0) return false;
		GtkWidget *plug = gtk_plug_new(Window(parent->x11));
		if (!plug) return false;
		gtk_window_set_default_size(GTK_WINDOW(plug), int(width), int(height));
		gtk_container_remove(GTK_CONTAINER(window), view()); // `web` holds it
		gtk_container_add(GTK_CONTAINER(plug), view());
		gtk_widget_destroy(window);
		window = plug;
		// Hosts give us a plain X11 window that doesn't speak XEmbed: showing ours and bringing the keyboard to it, which the
		// protocol leaves to the host, is up to us
		g_signal_connect(view(), "button-press-event", G_CALLBACK(+[](GtkWidget *, GdkEvent *, gpointer self) -> gboolean {
			                 static_cast<LinuxEditor *>(self)->takeKeyboard();
			                 return FALSE;
		                 }),
		                 this);
		gtk_widget_show_all(plug);
		map(true);
		setSize(width, height);
		return true;
	}
	void setSize(uint32_t w, uint32_t h) override {
		width = w;
		height = h;
		if (GTK_IS_OFFSCREEN_WINDOW(window)) return;
		gtk_window_resize(GTK_WINDOW(window), int(w), int(h));
		if (auto *inner = gtk_widget_get_window(window)) gdk_window_move_resize(inner, 0, 0, int(w), int(h));
	}
	void setVisible(bool visible) override {
		if (GTK_IS_PLUG(window)) map(visible);
	}

	void pump() override {
		// inside a GLib loop (the standalone app's, or a GTK host's) everything runs without our help
		if (g_main_depth() > 0 || (window && GTK_IS_PLUG(window) && !exists(window))) return;
		for (int i = 0; i < 200 && g_main_context_iteration(nullptr, FALSE); ++i) {}
	}

private:
	GtkWidget *view() const { return static_cast<GtkWidget *>(web->getViewHandle()); }

	void map(bool visible) {
		const Trap trap; // hidden as the first step of closing
		auto *inner = gtk_widget_get_window(window);
		(visible ? XMapWindow : XUnmapWindow)(GDK_WINDOW_XDISPLAY(inner), GDK_WINDOW_XID(inner));
		XFlush(GDK_WINDOW_XDISPLAY(inner));
	}
	void takeKeyboard() {
		if (!GTK_IS_PLUG(window)) return;
		auto *display = GDK_WINDOW_XDISPLAY(gtk_widget_get_window(window));
		const auto id = GDK_WINDOW_XID(gtk_widget_get_window(window));
		XSetInputFocus(display, id, RevertToParent, CurrentTime);
		for (const long message : {1L /* XEMBED_WINDOW_ACTIVATE */, 4L /* XEMBED_FOCUS_IN */}) { // what an embedder would say
			XEvent e{};
			e.xclient.type = ClientMessage;
			e.xclient.window = id;
			e.xclient.message_type = XInternAtom(display, "_XEMBED", False);
			e.xclient.format = 32;
			e.xclient.data.l[0] = CurrentTime;
			e.xclient.data.l[1] = message;
			XSendEvent(display, id, False, NoEventMask, &e);
		}
		XFlush(display);
		gtk_widget_grab_focus(view());
	}

	Plugin &plugin;
	std::unique_ptr<choc::ui::WebView> web;
	GtkWidget *window = nullptr;
	choc::messageloop::Timer timer;
};

} // namespace

const char *Editor::windowApi() { return CLAP_WINDOW_API_X11; }

std::unique_ptr<Editor> Editor::create(Plugin &plugin) {
	auto editor = std::make_unique<LinuxEditor>(plugin);
	if (!editor->create()) return nullptr;
	return editor;
}

} // namespace breadboard
