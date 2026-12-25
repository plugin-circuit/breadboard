#pragma once
// The webview's page, the same on every system: serves its files and answers its requests.
#include <choc/gui/choc_WebView.h>

#include <memory>

namespace breadboard {

class Plugin;

std::unique_ptr<choc::ui::WebView> makePage(Plugin &plugin); // nullptr if the webview doesn't start

} // namespace breadboard
