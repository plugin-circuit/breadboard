#pragma once
// One compiled Faust patch, running: the WCLAP and where its controls sit among the DAW's parameters.
// Built and destroyed on the main thread. While it plays the audio thread owns `inner`'s processing; `controls`,
// `slots` and `order` never change after build(), `values` are atomics.
#include "State.h"
#include "core/InnerHost.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace breadboard {

// What a patch is, as its compiled descriptor says
enum class Kind : uint8_t { Synth, Effect, Midi };

struct Control {
	clap_id id = 0;
	std::string name, group;
	double min = 0, max = 1, def = 0;
	bool stepped = false;
	int slot = -1; // its DAW parameter, -1 for none

	double toInner(double normalized) const;
	double toNormalized(double value) const;
};

struct Patch {
	uint64_t generation = 0;
	Kind kind = Kind::Synth;
	std::string source, name;
	std::vector<uint8_t> module;
	std::unique_ptr<plugincircuit::InnerPlugin> inner;

	std::vector<Control> controls;                 // what a user can turn, in the patch's order
	std::unique_ptr<std::atomic<double>[]> values; // one per control
	std::array<int, kNumSlots> slots{};            // DAW parameter -> index into controls, -1 for none
	std::vector<std::pair<clap_id, uint32_t>> order; // sorted (id, index): lookup on the audio thread
	uint32_t tail = 0;

	int find(clap_id id) const; // index into controls, -1 for none

	// Main thread: creates the plugin, inactive. `inner` state, else the values of `previous` that its user changed.
	// `map` is updated: a control keeps its DAW parameter for as long as it exists.
	static std::unique_ptr<Patch> build(std::shared_ptr<plugincircuit::WclapModule> wclap,
	                                    plugincircuit::InnerHostCallbacks callbacks, SlotMap &map, const Patch *previous,
	                                    const std::vector<uint8_t> *innerState, std::string &error);
};

// Any thread but the audio thread: compiles the module to native code.
std::shared_ptr<plugincircuit::WclapModule> openModule(const std::vector<uint8_t> &module, std::string &error);

void assignSlots(std::vector<Control> &controls, SlotMap &map);

} // namespace breadboard
