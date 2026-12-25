// The plugin without its editor: patches arrive through the state, as a DAW project brings them.
// breadboard-host-test <Breadboard.clap> <folder with compiled tests/patches>
#include "State.h"
#include "TestHost.h"

#include <cmath>
#include <fstream>
#include <iterator>

using breadboard::SavedState;

static std::vector<uint8_t> bytesOf(const SavedState &s) {
	std::vector<uint8_t> out;
	const clap_ostream stream{&out, [](const clap_ostream *o, const void *data, uint64_t size) -> int64_t {
		                          auto *p = (const uint8_t *)data;
		                          auto *v = (std::vector<uint8_t> *)o->ctx;
		                          v->insert(v->end(), p, p + size);
		                          return int64_t(size);
	                          }};
	CHECK(writeState(s, &stream));
	return out;
}

int main(int argc, char **argv) {
	CHECK(argc == 3, "usage: breadboard-host-test <Breadboard.clap> <fixtures>");
	const std::string bundle = argv[1], fixtures = argv[2];
	auto patch = [&](const std::string &name) {
		std::ifstream f(fixtures + "/" + name + ".wasm", std::ios::binary);
		CHECK(f, "%s", name.c_str());
		SavedState s;
		s.draft = s.source = "// " + name;
		s.name = name;
		s.module.assign(std::istreambuf_iterator<char>(f), {});
		return bytesOf(s);
	};
	countAudioAllocations();
	const auto a = patch("tone-a"), b = patch("tone-b");

	{
		TestHost h(bundle, true);
		h.start();
		h.note(69, true);
		CHECK(peak(h.record(4800)) == 0, "silent without a patch");

		// the key is still down when the patch arrives
		CHECK(h.load(a));
		h.record(9600);
		auto x = h.record(24000);
		CHECK(std::abs(frequency(x) - 440) < 5, "%f Hz", frequency(x));
		CHECK(std::abs(peak(x) - 0.5) < 0.02, "peak %f", peak(x));
		const int level = h.paramNamed("Level"); // Faust sorts controls by name
		CHECK(level == 1 && h.paramNamed("Extra") == 0);

		// automation reaches the control
		h.automate(clap_id(level), 0.2);
		h.record(4800);
		CHECK(std::abs(peak(h.record(9600)) - 0.2) < 0.02);
		char text[64];
		CHECK(h.params->value_to_text(h.plugin, clap_id(level), 0.2, text, sizeof(text)) && std::strtod(text, nullptr) == 0.2, "%s", text);
		const auto saved = h.save();

		// another patch while the note sounds: the note plays on, without a click
		const auto from = h.position();
		CHECK(h.load(b));
		h.record(9600);
		const auto swapped = h.since(from);
		float jump = 0;
		for (size_t i = 1; i < swapped.size(); ++i) jump = std::max(jump, std::abs(swapped[i] - swapped[i - 1]));
		CHECK(jump < 0.13, "largest step %f", jump); // the tone's own: 0.9 * 2 pi * 880 / 48000 = 0.104, plus the fade
		x = h.record(24000);
		CHECK(std::abs(frequency(x) - 880) < 5, "%f Hz", frequency(x));
		h.note(69, false);
		h.record(9600);
		CHECK(peak(h.record(4800)) < 1e-3, "the note ends in the new patch");

		// a broken state changes nothing
		auto broken = saved;
		broken.resize(broken.size() / 2);
		CHECK(!h.load(broken) && h.paramNamed("Bright") >= 0);
		CHECK(!h.load({1, 2, 3}));

		// a project reopens as it was
		TestHost other(bundle, true);
		CHECK(other.load(saved));
		double value = 0;
		CHECK(other.params->get_value(other.plugin, clap_id(level), &value) && std::abs(value - 0.2) < 1e-6, "%f", value);
		other.start();
		other.note(69, true);
		other.record(9600);
		x = other.record(9600);
		CHECK(std::abs(peak(x) - 0.2) < 0.02 && std::abs(frequency(x) - 440) < 10, "peak %f", peak(x));

		// many swaps in a row, some replaced before they play
		for (int i = 0; i < 100; ++i) {
			CHECK(other.load(i % 2 ? a : b));
			if (i % 3 == 0) other.record(256);
		}
		other.record(9600);
		CHECK(std::abs(frequency(other.record(24000)) - 440) < 5);
		// stop and start again with the patch in place
		other.stop();
		other.start();
		other.note(69, true);
		other.record(9600);
		CHECK(peak(other.record(4800)) > 0.4);
	}
	{
		TestHost h(bundle, false);
		h.input = 0.5f;
		h.start();
		h.record(256);
		CHECK(peak(h.record(4800)) == 0.5f, "passes through without a patch");
		CHECK(h.load(patch("gain-fx")));
		h.record(9600);
		CHECK(std::abs(peak(h.record(4800)) - 0.25f) < 1e-4);
		CHECK(h.load(patch("blow-up")));
		h.record(9600);
		CHECK(peak(h.record(9600)) <= 2.0f, "runaway feedback is held");
	}
	checkAudioAllocations();
	std::puts("ok");
	std::_Exit(0);
}
