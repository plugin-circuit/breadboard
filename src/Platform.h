#pragma once
// Where this code and its files are, on each system.
//   macOS          <bundle>/Contents/MacOS/Breadboard, breadboard-mcp   <bundle>/Contents/Resources/breadboard
//   Windows, Linux <folder>/Breadboard.clap (.vst3, .exe ...)           <folder>/Breadboard.resources, breadboard-mcp in it
#include <filesystem>
#include <string>

namespace breadboard::platform {

std::filesystem::path binary();    // the plugin (or app, or breadboard-mcp) this code is in; empty if unknown
std::filesystem::path resources(); // index.html and faust/ are in it
std::filesystem::path helper();    // breadboard-mcp
bool isAudioUnit(); // this code runs from a .component: the host's name is the DAW's there
int processId();

// UTF-8 both ways: Windows' own narrow strings are in the user's code page
std::string text(const std::filesystem::path &path);
std::filesystem::path path(const std::string &utf8);

} // namespace breadboard::platform
