// A plain X11 window, as a DAW without GTK has it: only the plugin's own timer runs GTK's events.
#include "TestWindow.h"

#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <gtk/gtkx.h>
#include <webkit2/webkit2.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace testwindow {

namespace {

Display *display = nullptr;
std::filesystem::path target;
bool answering = false;

GtkWidget *findIn(GtkWidget *widget) {
	if (WEBKIT_IS_WEB_VIEW(widget)) return widget;
	GtkWidget *found = nullptr;
	if (GTK_IS_CONTAINER(widget)) {
		GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
		for (GList *c = children; c && !found; c = c->next) found = findIn(GTK_WIDGET(c->data));
		g_list_free(children);
	}
	return found;
}

void answerDialogs() {
	if (!answering) return;
	static bool named = false, answered = false; // a dialog finds the file a moment after it was named, and closes a moment after its answer
	GtkWidget *dialog = nullptr;
	GList *windows = gtk_window_list_toplevels();
	for (GList *w = windows; w; w = w->next)
		if (GTK_IS_FILE_CHOOSER_DIALOG(w->data) && gtk_widget_get_visible(GTK_WIDGET(w->data))) dialog = GTK_WIDGET(w->data);
	g_list_free(windows);
	if (!dialog) {
		named = answered = false;
	} else if (answered) {
	} else if (target.empty()) {
		answered = true;
		gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
	} else if (!named) {
		named = true;
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), target.parent_path().c_str());
		gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), target.filename().c_str());
	} else if (char *name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog))) {
		answered = target == name;
		g_free(name);
		if (answered) gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
	}
}

} // namespace

void start() {
	display = XOpenDisplay(nullptr);
	if (!display) {
		std::fprintf(stderr, "No X display: run this under xvfb-run\n");
		std::_Exit(1);
	}
}

clap_window open(uint32_t width, uint32_t height) {
	const auto window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, width, height, 0, 0, 0);
	XMapWindow(display, window);
	XSync(display, False);
	clap_window w{};
	w.api = CLAP_WINDOW_API_X11;
	w.x11 = window;
	return w;
}

void close(const clap_window &window) {
	XDestroyWindow(display, window.x11);
	XSync(display, False);
}

void pump(double seconds, const std::function<void()> &eachRound) {
	const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
	do {
		while (XPending(display)) {
			XEvent e;
			XNextEvent(display, &e);
		}
		eachRound();
		answerDialogs();
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	} while (std::chrono::steady_clock::now() < end);
}

Web find(const clap_window &) {
	GtkWidget *found = nullptr;
	GList *windows = gtk_window_list_toplevels();
	for (GList *w = windows; w && !found; w = w->next)
		if (GTK_IS_PLUG(w->data)) found = findIn(GTK_WIDGET(w->data));
	g_list_free(windows);
	return found;
}

Web show(const std::string &html, const std::function<void()> &) {
	GtkWidget *window = gtk_offscreen_window_new(), *web = webkit_web_view_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 640, 400);
	gtk_container_add(GTK_CONTAINER(window), web);
	gtk_widget_show_all(window);
	webkit_web_view_load_html(WEBKIT_WEB_VIEW(web), html.c_str(), nullptr);
	return web;
}

std::string js(Web web, const std::string &code, const std::function<void()> &eachRound) {
	struct Answer {
		std::string text;
		bool done = false;
	};
	auto *answer = new Answer; // left alone if it never comes
	webkit_web_view_evaluate_javascript(
		WEBKIT_WEB_VIEW(web), code.c_str(), -1, nullptr, nullptr, nullptr,
		[](GObject *source, GAsyncResult *result, gpointer to) {
			auto *a = static_cast<Answer *>(to);
			GError *error = nullptr;
			if (JSCValue *value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), result, &error)) {
				if (jsc_value_is_boolean(value)) {
					a->text = jsc_value_to_boolean(value) ? "1" : "0";
				} else if (!jsc_value_is_undefined(value) && !jsc_value_is_null(value)) {
					char *text = jsc_value_to_string(value);
					a->text = text;
					g_free(text);
				}
				g_object_unref(value);
			} else {
				a->text = std::string("JS error: ") + error->message;
				g_error_free(error);
			}
			a->done = true;
		},
		answer);
	for (int i = 0; i < 1000 && !answer->done; ++i) pump(0.005, eachRound);
	return answer->done ? answer->text : "JS timed out";
}

void picture(Web web, const std::string &file, const std::function<void()> &eachRound) {
	(void)web;
	pump(0.2, eachRound);
	// what is on the screen, so that a window that draws nothing is seen
	GdkWindow *root = gdk_get_default_root_window();
	if (GdkPixbuf *shot = gdk_pixbuf_get_from_window(root, 0, 0, gdk_window_get_width(root), gdk_window_get_height(root))) {
		gdk_pixbuf_save(shot, file.c_str(), "png", nullptr, nullptr);
		int bright = 0;
		const auto *pixels = gdk_pixbuf_read_pixels(shot);
		for (size_t i = 0, n = gdk_pixbuf_get_byte_length(shot); i < n; ++i) bright += pixels[i] > 100;
		if (bright < 1000) std::fprintf(stderr, "FAILED: the window on the screen is empty\n"), std::_Exit(1);
		g_object_unref(shot);
	}
}

void saveTo(const std::filesystem::path &file) {
	target = file;
	answering = true;
}

} // namespace testwindow
