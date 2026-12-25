#include "Patch.h"

#include "Platform.h"

#include "core/Util.h"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace breadboard {

namespace fs = std::filesystem;
using namespace plugincircuit;

double Control::toInner(double normalized) const {
	const double v = min + std::clamp(normalized, 0.0, 1.0) * (max - min);
	return stepped ? std::round(v) : v;
}
double Control::toNormalized(double value) const {
	return max > min ? std::clamp((value - min) / (max - min), 0.0, 1.0) : 0.0;
}

int Patch::find(clap_id id) const {
	const auto it = std::lower_bound(order.begin(), order.end(), std::pair<clap_id, uint32_t>(id, 0));
	return it != order.end() && it->first == id ? int(it->second) : -1;
}

// New controls take parameters never used before, then those whose control is gone: a line commented out for a moment
// doesn't lose its automation.
void assignSlots(std::vector<Control> &controls, SlotMap &map) {
	auto has = [&](int64_t id) {
		return std::any_of(controls.begin(), controls.end(), [&](const Control &c) { return int64_t(c.id) == id; });
	};
	for (auto &c : controls) {
		auto it = std::find(map.begin(), map.end(), int64_t(c.id));
		if (it == map.end()) it = std::find(map.begin(), map.end(), kNoControl);
		if (it == map.end()) it = std::find_if(map.begin(), map.end(), [&](int64_t id) { return !has(id); });
		if (it == map.end()) continue;
		*it = c.id;
		c.slot = int(it - map.begin());
	}
}

// The bridge opens folders, and has read the module once it returned: the folder only lives that long. Compiling the
// same module again is quick, Wasmtime caches by content.
std::shared_ptr<WclapModule> openModule(const std::vector<uint8_t> &module, std::string &error) {
	static std::atomic<uint64_t> counter{0};
	std::error_code ec;
	const auto dir = fs::temp_directory_path(ec) / ("breadboard-" + std::to_string(platform::processId()) + "-" +
	                                                std::to_string(uintptr_t(&counter)) + "-" + std::to_string(counter++));
	fs::create_directories(dir, ec);
	std::ofstream file(dir / "module.wasm", std::ios::binary);
	file.write((const char *)module.data(), std::streamsize(module.size()));
	file.close();
	std::shared_ptr<WclapModule> opened;
	if (file) opened = WclapLibrary::open(platform::text(dir), "", error);
	else error = "Can't write to " + platform::text(dir);
	fs::remove_all(dir, ec);
	return opened;
}

std::unique_ptr<Patch> Patch::build(std::shared_ptr<WclapModule> wclap, InnerHostCallbacks callbacks, SlotMap &map,
                                    const Patch *previous, const std::vector<uint8_t> *innerState, std::string &error) {
	const auto descriptors = wclap->descriptors();
	if (descriptors.empty()) {
		error = "The compiled patch holds no plugin";
		return nullptr;
	}
	auto patch = std::make_unique<Patch>();
	auto is = [&](const char *feature) {
		const auto &f = descriptors[0].features;
		return std::find(f.begin(), f.end(), feature) != f.end();
	};
	patch->kind = is(CLAP_PLUGIN_FEATURE_NOTE_EFFECT) ? Kind::Midi : is(CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) ? Kind::Effect : Kind::Synth;
	patch->inner = InnerPlugin::create(std::move(wclap), descriptors[0].id, std::move(callbacks), error);
	if (!patch->inner) return nullptr;

	for (const auto &p : patch->inner->params()) {
		if (p.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) continue; // the transport's, not the user's
		patch->controls.push_back({p.id, p.name, p.module, p.minValue, p.maxValue, p.defaultValue, p.stepped()});
	}
	assignSlots(patch->controls, map);
	patch->slots.fill(-1);
	for (uint32_t i = 0; i < patch->controls.size(); ++i) {
		const auto &c = patch->controls[i];
		if (c.slot >= 0) patch->slots[size_t(c.slot)] = int(i);
		patch->order.emplace_back(c.id, i);
	}
	std::sort(patch->order.begin(), patch->order.end());

	if (innerState) {
		if (!innerState->empty()) patch->inner->loadState(*innerState);
	} else if (previous) {
		// what the user turned stays; what they left at its default follows the code
		std::vector<clap_event_param_value> events;
		for (const auto &c : patch->controls) {
			const int i = previous->find(c.id);
			if (i < 0) continue;
			const double was = previous->values[size_t(i)].load(std::memory_order_relaxed);
			const double tolerance = 1e-6 * std::abs(previous->controls[size_t(i)].max - previous->controls[size_t(i)].min);
			if (std::abs(was - previous->controls[size_t(i)].def) <= tolerance) continue;
			clap_event_param_value e{};
			e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
			e.param_id = c.id;
			e.note_id = e.port_index = e.channel = e.key = -1;
			e.value = std::clamp(was, c.min, c.max);
			events.push_back(e);
		}
		const clap_input_events in{
			.ctx = &events,
			.size = [](const clap_input_events *l) { return uint32_t(static_cast<decltype(events) *>(l->ctx)->size()); },
			.get = [](const clap_input_events *l, uint32_t i) -> const clap_event_header * {
				return &(*static_cast<decltype(events) *>(l->ctx))[i].header;
			},
		};
		const clap_output_events out{.ctx = nullptr, .try_push = [](const clap_output_events *, const clap_event_header *) { return true; }};
		if (!events.empty()) patch->inner->paramsFlush(&in, &out);
	}

	patch->values = std::make_unique<std::atomic<double>[]>(patch->controls.size());
	for (size_t i = 0; i < patch->controls.size(); ++i) {
		double v = patch->controls[i].def;
		patch->inner->paramValue(patch->controls[i].id, v);
		patch->values[i].store(v, std::memory_order_relaxed);
	}
	patch->tail = patch->inner->tail();
	return patch;
}

} // namespace breadboard
