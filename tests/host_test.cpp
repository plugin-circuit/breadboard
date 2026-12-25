// The plugin without its editor: patches arrive through the state, as a DAW project brings them.
// breadboard-host-test <Breadboard.clap> <folder with compiled tests/patches>
#include "State.h"
#include "TestHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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

	for (const char *name : {"tone-a", "ladder", "gain-fx", "chord"}) { // published plugins are threaded, and play as loud
		const auto published = patch(std::string(name) + ".wclap/module");
		const std::string kind = !std::strcmp(name, "gain-fx") ? "fx" : !std::strcmp(name, "chord") ? "midi" : "synth";
		std::vector<float> sounds[2];
		size_t notes[2] = {};
		for (int threaded : {0, 1}) {
			TestHost h(bundle, kind);
			h.input = 0.25f;
			CHECK(h.load(threaded ? published : patch(name)), "%s", name);
			h.start();
			h.record(9600);
			h.takeSent();
			if (kind != "fx") h.note(57, true);
			sounds[threaded] = h.record(24000);
			for (int i = 0; threaded && i < 20; ++i) { // the project is saved while it plays
				h.save();
				h.record(512);
			}
			notes[threaded] = h.takeSent().size();
			h.stop();
		}
		CHECK(notes[1] >= notes[0] && (kind != "midi" || notes[1] > 0), "%s: %zu and %zu notes", name, notes[0], notes[1]);
		if (kind != "midi") CHECK(peak(sounds[1]) > 0.005, "%s is silent", name);
		// not sample by sample: the audio thread runs on its own, so a note may start a block earlier or later
		auto loudness = [](const std::vector<float> &x) {
			double sum = 0;
			for (float v : x) sum += double(v) * v;
			return std::sqrt(sum / double(x.size()));
		};
		const double one = loudness(sounds[0]), two = loudness(sounds[1]);
		CHECK(kind == "midi" || std::abs(20 * std::log10(two / one)) < 1.5, "%s: %f and %f", name, one, two);
	}

	{
		TestHost h(bundle, "synth");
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
		TestHost other(bundle, "synth");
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
		TestHost h(bundle, "fx");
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
	auto keys = [](const std::vector<TestHost::Sent> &sent, bool on) {
		std::vector<int> out;
		for (const auto &n : sent)
			if (n.on == on) out.push_back(n.key);
		std::sort(out.begin(), out.end());
		return out;
	};
	using Keys = std::vector<int>;
	{
		// a MIDI effect in a DAW: notes in, notes out, no audio
		TestHost h(bundle, "midi");
		auto *audio = (const clap_plugin_audio_ports *)h.plugin->get_extension(h.plugin, CLAP_EXT_AUDIO_PORTS);
		auto *ports = (const clap_plugin_note_ports *)h.plugin->get_extension(h.plugin, CLAP_EXT_NOTE_PORTS);
		CHECK(audio->count(h.plugin, true) == 0 && audio->count(h.plugin, false) == 0);
		CHECK(ports->count(h.plugin, true) == 1 && ports->count(h.plugin, false) == 1);
		h.start();
		h.note(50, true);
		h.record(1024);
		CHECK(keys(h.takeSent(), true) == Keys{50}, "passes through without a patch");
		h.note(50, false);
		h.record(1024);
		CHECK(keys(h.takeSent(), false) == Keys{50});

		CHECK(h.load(patch("chord")));
		h.record(4800);
		h.takeSent();
		h.note(60, true);
		h.record(4800);
		CHECK((keys(h.takeSent(), true) == Keys{60, 64, 67}));
		h.note(60, false);
		h.record(4800);
		CHECK((keys(h.takeSent(), false) == Keys{60, 64, 67}));

		// swapped while a chord sounds: its notes end, the held key plays in the new patch
		h.note(48, true);
		h.record(4800);
		h.takeSent();
		h.playing = true;
		CHECK(h.load(patch("arp")));
		h.note(55, true);
		h.record(48000);
		const auto sent = h.takeSent();
		const auto ends = keys(sent, false);
		for (int key : {48, 52, 55}) CHECK(std::count(ends.begin(), ends.end(), key) > 0, "%d hangs", key);
		std::vector<TestHost::Sent> steps;
		for (const auto &n : sent)
			if (n.on) steps.push_back(n);
		CHECK(steps.size() >= 7, "%zu steps", steps.size());
		for (size_t i = steps.size() - 5; i < steps.size(); ++i) {
			CHECK(steps[i].key != steps[i - 1].key && (steps[i].key == 48 || steps[i].key == 55), "key %d", steps[i].key);
			CHECK(std::abs(double(steps[i].at - steps[i - 1].at) - 6000) <= 2 * 64, "step of %zu samples", steps[i].at - steps[i - 1].at);
		}
	}
	{
		// the app: all kinds in one window, no transport from the host
		TestHost h(bundle, "app");
		h.start();
		CHECK(h.load(patch("chord")));
		h.record(4800);
		CHECK(peak(h.record(4800)) == 0);
		h.note(57, true);
		h.record(2400);
		CHECK(peak(h.record(9600)) > 0.05, "the chord plays the test sound");
		CHECK(h.takeSent().empty(), "the app has no MIDI output");

		CHECK(h.load(patch("gain-fx"))); // the key is still down: now it feeds the effect
		h.record(9600);
		auto x = h.record(24000);
		CHECK(peak(x) > 0.02 && std::abs(frequency(x) - 220) < 5, "peak %f, %f Hz", peak(x), frequency(x));
		h.note(57, false);
		h.record(48000);
		CHECK(peak(h.record(4800)) < 1e-3, "the key ends the test sound");

		CHECK(h.load(a));
		h.record(9600);
		h.note(69, true);
		h.record(4800);
		CHECK(std::abs(frequency(h.record(24000)) - 440) < 5, "and a synth");
		h.note(69, false);

		CHECK(h.load(patch("arp")));
		h.note(69, true);
		h.record(9600);
		x = h.record(48000);
		int onsets = 0; // it is silent between the steps
		auto loud = [&](size_t i) { return peak({x.begin() + long(i), x.begin() + long(i + 480)}) > 0.05f; };
		for (size_t i = 480; i < x.size(); i += 480) onsets += loud(i) && !loud(i - 480);
		CHECK(onsets >= 6 && onsets <= 10, "%d steps in a second", onsets);
	}
	checkAudioAllocations();
	std::puts("ok");
	std::_Exit(0);
}
