#pragma once
// Numbers for an agent that can't hear: how loud a recording is and which frequencies it holds.
#include <choc/containers/choc_Value.h>

#include <vector>

namespace breadboard {

struct Recording {
	std::vector<float> samples; // mono, allocated before the audio thread gets it
	size_t used = 0;
};

choc::value::Value analyse(const Recording &recording, double sampleRate);

} // namespace breadboard
