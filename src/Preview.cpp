#include "Preview.h"

#include <cmath>
#include <numbers>

namespace breadboard {

void Preview::reset() {
	voices_.fill({});
	count_ = 0;
}

void Preview::add(const clap_event_header *h) {
	if (const auto n = noteOf(h); n && count_ < events_.size()) events_[count_++] = {h->time, *n};
}

void Preview::start(const NoteChange &n) {
	// a free voice, else the quietest
	auto *voice = &voices_[0];
	for (auto &v : voices_) {
		if (v.key < 0) {
			voice = &v;
			break;
		}
		if (v.level < voice->level) voice = &v;
	}
	*voice = {};
	voice->channel = std::max(n.channel, 0);
	voice->key = std::max(n.key, 0);
	voice->step = 440.0f * std::exp2(float(voice->key - 69) / 12) / rate_;
	voice->gain = 0.2f * n.velocity;
	voice->level = voice->bright = 1;
}

void Preview::render(float *out, uint32_t frames) {
	const float attack = 1 / (0.003f * rate_);
	const float decay = std::exp(-1 / (1.5f * rate_)), release = std::exp(-1 / (0.02f * rate_)), dull = std::exp(-1 / (0.3f * rate_));
	size_t next = 0;
	for (uint32_t i = 0; i < frames; ++i) {
		for (; next < count_ && events_[next].time <= i; ++next) {
			const auto &n = events_[next].note;
			for (auto &v : voices_)
				if (v.key >= 0 && (n.channel < 0 || v.channel == n.channel) && (n.key < 0 || v.key == n.key)) v.released = true;
			if (n.velocity > 0) start(n);
		}
		float sum = 0;
		for (auto &v : voices_) {
			if (v.key < 0) continue;
			// a saw's first partials, the upper ones fading first
			float partial = 1, x = 0;
			for (int h = 1; h <= 6 && v.step * float(h) < 0.45f; ++h) {
				x += partial / float(h) * std::sin(2 * std::numbers::pi_v<float> * v.phase * float(h));
				partial *= 0.4f + 0.5f * v.bright;
			}
			v.attack = std::min(1.0f, v.attack + attack);
			sum += x * v.gain * v.attack * v.level;
			v.phase += v.step;
			v.phase -= std::floor(v.phase);
			v.bright *= dull;
			v.level *= v.released ? release : decay;
			if (v.level < 1e-4f) v.key = -1;
		}
		out[i] = sum;
	}
	count_ = 0;
}

} // namespace breadboard
