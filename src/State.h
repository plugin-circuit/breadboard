#pragma once
// What the DAW project keeps: the code in the editor, and the compiled patch with its values, so a project plays
// without the compiler (which needs the editor open).
#include <clap/clap.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace breadboard {

inline constexpr uint32_t kNumSlots = 32;           // DAW parameters
inline constexpr int64_t kNoControl = -1;
using SlotMap = std::array<int64_t, kNumSlots>;      // the patch's parameter id on each DAW parameter

struct SavedState {
	std::string draft;                 // the editor's text, maybe not compiled
	std::string source;                // what `module` was compiled from
	std::string name;
	std::string ui;                    // the custom interface, an HTML page; empty for none
	std::string view = "generic";      // or "custom"
	std::string visual = "off";        // the live view: "wave" or "spectrum"
	std::string shape = "auto";        // of its window with the generic sliders: "square", "classic", "wide" or "tall"
	SlotMap slots;
	std::array<double, kNumSlots> values{};
	std::vector<uint8_t> module;       // the WCLAP, empty for none
	std::vector<uint8_t> inner;        // its own state
	SavedState() { slots.fill(kNoControl); }
};

bool writeState(const SavedState &state, const clap_ostream *stream);
std::optional<SavedState> readState(const clap_istream *stream);

} // namespace breadboard
