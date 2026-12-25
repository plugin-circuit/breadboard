#pragma once
// What the window test needs from each system: a host window, the page's webview in it, and answers to the save dialog.
#include <clap/clap.h>

#include <filesystem>
#include <functional>
#include <string>

namespace testwindow {

void start(); // first of all
clap_window open(uint32_t width, uint32_t height);
void close(const clap_window &window);

// runs the system's events; `eachRound` stands for what else the host does meanwhile (its timers)
void pump(double seconds, const std::function<void()> &eachRound);

using Web = void *;
Web find(const clap_window &window);                                         // the plugin's page
Web show(const std::string &html, const std::function<void()> &eachRound);   // a page of our own
std::string js(Web web, const std::string &code, const std::function<void()> &eachRound); // true is "1", false "0", nothing ""
void picture(Web web, const std::string &file, const std::function<void()> &eachRound);

// The next save dialogs answer with this file, or with cancel if it is empty
void saveTo(const std::filesystem::path &file);

} // namespace testwindow
