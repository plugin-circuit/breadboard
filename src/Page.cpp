#include "Plugin.h" // before Page.h: on Linux that brings X11's macros, `None` among them

#include "Page.h"
#include "Platform.h"
#include "core/Util.h"

#include <choc/text/choc_StringUtilities.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>

namespace breadboard {

namespace fs = std::filesystem;

namespace {

const char *mimeType(const fs::path &file) {
	const auto ext = file.extension();
	if (ext == ".html") return "text/html";
	if (ext == ".js") return "text/javascript";
	if (ext == ".css") return "text/css";
	if (ext == ".wasm") return "application/wasm";
	return "application/octet-stream";
}

using Resource = choc::ui::WebView::Options::Resource;

std::optional<Resource> readFile(const fs::path &file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return {};
	Resource r;
	r.data.assign(std::istreambuf_iterator<char>(in), {});
	r.mimeType = mimeType(file);
	return r;
}

std::optional<Resource> serve(std::string path) {
	path = path.substr(0, path.find_first_of("?#"));
	const auto relative = fs::path(path == "/" ? "index.html" : path.substr(path.find_first_not_of('/'))).lexically_normal();
	if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return {};
	// the user's own build of Faust goes first (LGPL-2.1: it's replaceable without touching our signed bundle)
	if (*relative.begin() == "faust")
		if (auto own = readFile(plugincircuit::Paths::root() / "breadboard" / relative)) return own;
	return readFile(platform::resources() / relative);
}

// A custom interface runs in a frame of the page, and WebKit lets every frame post to the native side. So the page itself
// gets a secret in its HTML, which the frame can't read, and only requests that carry it are answered.
std::string makeToken() {
	std::random_device random;
	std::string token;
	for (int i = 0; i < 8; ++i) token += choc::text::createHexString(uint32_t(random()), 8);
	return token;
}

} // namespace

std::unique_ptr<choc::ui::WebView> makePage(Plugin &plugin) {
	const std::string token = makeToken();
	choc::ui::WebView::Options options;
	options.acceptsFirstMouseClick = true;
	options.transparentBackground = true;
	options.fetchResource = [token](const std::string &path) {
		auto resource = serve(path);
		if (resource && resource->mimeType == "text/html") {
			static constexpr std::string_view kPlace = "BREADBOARD_TOKEN";
			const auto at = std::search(resource->data.begin(), resource->data.end(), kPlace.begin(), kPlace.end());
			if (at != resource->data.end()) {
				const auto next = resource->data.erase(at, at + std::ptrdiff_t(kPlace.size()));
				resource->data.insert(next, token.begin(), token.end());
			}
		}
		return resource;
	};
	// WebView2 starts asynchronously and refuses to bind before that: here the page hasn't loaded yet on any system
	options.webviewIsReady = [&plugin, token](choc::ui::WebView &page) {
		page.bind("breadboardRequest", [&plugin, token](const choc::value::ValueView &args) -> choc::value::Value {
			if (!args.isArray() || args.size() < 3 || !args[0].isString() || args[2].getWithDefault<std::string>("") != token) return {};
			return plugin.request(args[0].getWithDefault<std::string>(""), args[1]);
		});
	};
	auto web = std::make_unique<choc::ui::WebView>(options);
	return web->loadedOK() ? std::move(web) : nullptr;
}

} // namespace breadboard
