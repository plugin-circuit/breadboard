#pragma once
// The app's test sound: a plain keyboard voice. It plays the notes a MIDI effect sends, and it is what an audio effect
// hears when you play keys. Audio thread only; allocates nothing.
#include "Notes.h"

namespace breadboard {

class Preview {
public:
	void setSampleRate(double rate) { rate_ = float(rate); }
	void reset();
	void add(const clap_event_header *h);     // for the next render(), in time order
	void render(float *out, uint32_t frames); // mono, replaces what is there

private:
	struct Voice {
		int channel = 0, key = -1; // -1: free
		float phase = 0, step = 0, gain = 0, attack = 0, level = 0, bright = 0;
		bool released = false;
	};
	struct Event {
		uint32_t time;
		NoteChange note;
	};
	void start(const NoteChange &n);

	float rate_ = 48000;
	std::array<Voice, 16> voices_;
	std::array<Event, 512> events_;
	size_t count_ = 0;
};

} // namespace breadboard
