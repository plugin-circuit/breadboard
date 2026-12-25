#pragma once
// Numbers for an agent that can't hear: how loud a recording is, which frequencies it holds, which notes were sent.
#include <choc/containers/choc_Value.h>

#include <array>
#include <vector>

namespace breadboard {

struct Recording {
	std::vector<float> samples; // mono, allocated before the audio thread gets it
	size_t used = 0;
	bool audio = true; // false: a MIDI effect in a DAW, there is only silence to measure
	struct Note {
		size_t at; // in samples
		int key;
		float velocity; // 0: the note ends
	};
	std::array<Note, 256> notes; // what a MIDI effect sent
	size_t noteCount = 0;
};

choc::value::Value analyse(const Recording &recording, double sampleRate);

} // namespace breadboard
