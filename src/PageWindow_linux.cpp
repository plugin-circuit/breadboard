#include "PageWindow.h"

#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>

namespace breadboard {

namespace {

class LinuxPageWindow final : public PageWindow {
public:
	explicit LinuxPageWindow(void *v) : view(static_cast<GtkWidget *>(v)) {}
	~LinuxPageWindow() override {
		if (question) gtk_widget_destroy(question);
		if (dialog) g_object_unref(dialog);
	}

	void saveFile(const std::string &name, std::vector<uint8_t> data, Saved done) override {
		if (question) gtk_widget_destroy(std::exchange(question, nullptr));
		if (dialog) g_object_unref(dialog);
		dialog = gtk_file_chooser_native_new("Save", nullptr, GTK_FILE_CHOOSER_ACTION_SAVE, "_Save", "_Cancel");
		gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), name.c_str());
		saving = {std::move(data), std::move(done)};
		g_signal_connect(dialog, "response", G_CALLBACK(+[](GtkNativeDialog *, gint response, gpointer self) {
			                 static_cast<LinuxPageWindow *>(self)->chosen(response == GTK_RESPONSE_ACCEPT);
		                 }),
		                 this);
		gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
	}

	void snapshot(double x, double y, double w, double h, std::function<void(std::vector<uint8_t>)> done) override {
		struct Order {
			std::weak_ptr<bool> open;
			double x, y, w, h;
			std::function<void(std::vector<uint8_t>)> done;
		};
		webkit_web_view_get_snapshot(
			WEBKIT_WEB_VIEW(view), WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
			[](GObject *source, GAsyncResult *result, gpointer data) {
				const std::unique_ptr<Order> order(static_cast<Order *>(data));
				cairo_surface_t *whole = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(source), result, nullptr);
				std::vector<uint8_t> png;
				if (whole) {
					auto *part = cairo_surface_create_for_rectangle(whole, std::floor(order->x), std::floor(order->y), std::max(1.0, std::floor(order->w)), std::max(1.0, std::floor(order->h)));
					cairo_surface_write_to_png_stream(part, [](void *to, const unsigned char *bytes, unsigned int size) {
						auto &out = *static_cast<std::vector<uint8_t> *>(to);
						out.insert(out.end(), bytes, bytes + size);
						return CAIRO_STATUS_SUCCESS;
					}, &png);
					cairo_surface_destroy(part);
					cairo_surface_destroy(whole);
				}
				if (!order->open.expired()) order->done(std::move(png));
			},
			new Order{alive, x, y, w, h, std::move(done)});
	}

	void openInBrowser(const std::string &url) override {
		if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) g_app_info_launch_default_for_uri(url.c_str(), nullptr, nullptr);
	}

private:
	void chosen(bool accepted) {
		if (!accepted) return save({});
		char *name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
		const std::string path = name ? name : "";
		g_free(name);
		if (path.empty() || !g_file_test(path.c_str(), G_FILE_TEST_EXISTS)) return save(path);
		// GTK's own question would stop the host's event loop until it is answered
		question = gtk_message_dialog_new(nullptr, GtkDialogFlags(0), GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "Replace the file that is there?");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(question), "%s", path.c_str());
		gtk_window_set_keep_above(GTK_WINDOW(question), TRUE);
		replacing = path;
		g_signal_connect(question, "response", G_CALLBACK(+[](GtkDialog *, gint response, gpointer to) {
			                 auto *self = static_cast<LinuxPageWindow *>(to);
			                 gtk_widget_destroy(std::exchange(self->question, nullptr));
			                 self->save(response == GTK_RESPONSE_OK ? self->replacing : std::string());
		                 }),
		                 this);
		gtk_widget_show_all(question);
	}
	void save(const std::string &path) { // "": cancelled
		auto [data, done] = std::exchange(saving, {});
		if (!done) return;
		if (path.empty()) return done("", "");
		std::ofstream out(path, std::ios::binary);
		out.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
		out.close();
		if (out) done("", path);
		else done("The file couldn't be written", "");
	}

	GtkWidget *const view; // the WebKitWebView, which outlives this
	GtkWidget *question = nullptr;
	std::string replacing;
	GtkFileChooserNative *dialog = nullptr;
	std::pair<std::vector<uint8_t>, Saved> saving;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

} // namespace

std::unique_ptr<PageWindow> PageWindow::create(void *view) { return std::make_unique<LinuxPageWindow>(view); }

} // namespace breadboard
