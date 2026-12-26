#pragma once
// Breadboard: a CLAP plugin that plays the Faust patch written in its editor.
//
// The page compiles Faust to a WCLAP. A worker thread opens it (Wasmtime), the main thread builds a Patch from it and
// hands it to the audio thread, which fades the old one out, swaps, and fades the new one in. No locks: ownership
// travels through two atomic pointers.
//   pending_: main -> audio, the next patch. Main may take it back (a newer one arrived) until audio does.
//   retired_: audio -> main, the patch that stopped playing. Audio swaps only while this is empty.
// While the plugin isn't active there is no audio thread, and the main thread swaps `playing_` itself.
//
// In a DAW there is one plugin for each kind of patch, as a track fixes what it takes. The app runs all three in one
// window (`app_`): a test sound (Preview.h) plays what a MIDI effect sends, and feeds an audio effect from the keys.
#include "AgentServer.h"
#include "Editor.h"
#include "Listen.h"
#include "Notes.h"
#include "Patch.h"
#include "Preview.h"
#include "Upload.h"

#include <choc/containers/choc_SingleReaderSingleWriterFIFO.h>
#include <choc/containers/choc_Value.h>
#include <clap/clap.h>

#include <chrono>
#include <thread>

namespace breadboard {

class Plugin {
public:
	static const clap_plugin_descriptor descriptors[3]; // by Kind

	Plugin(const clap_host *host, Kind home);
	~Plugin();
	const clap_plugin *clapPlugin() const { return &plugin_; }

	// ---- the editor (main thread) ----
	choc::value::Value request(const std::string &command, const choc::value::ValueView &args);
	void releaseNotes(); // the on-screen keyboard went away
	void housekeeping(); // finishes loads, destroys retired patches
	bool requestResize(uint32_t w, uint32_t h) { return hostGui_ && hostGui_->request_resize(host_, w, h); }
	void serveAgent();   // answers AI agents (AgentServer.h)

private:
	struct Glue; // the CLAP C callbacks
	static const clap_plugin &vtable();

	// ---- main thread ----
	bool init();
	bool activate(double sampleRate, uint32_t minFrames, uint32_t maxFrames);
	void deactivate();
	bool save(const clap_ostream *stream);
	bool load(const clap_istream *stream);
	bool paramInfo(uint32_t index, clap_param_info *info) const;
	double paramValue(uint32_t slot) const;
	bool paramText(uint32_t slot, double value, char *out, uint32_t size) const;
	bool paramFromText(uint32_t slot, const char *text, double *value) const;
	void startLoad(std::string source, std::string name, std::vector<uint8_t> module);
	void publish(std::unique_ptr<Patch> patch);
	plugincircuit::InnerHostCallbacks callbacks();
	choc::value::Value poll(const choc::value::ValueView &args);
	choc::value::Value describeInstance() const;
	choc::value::Value describeInterface() const;
	choc::value::Value describeSong() const;
	void takeScreenshot(const choc::value::ValueView &area);
	std::string agentControl(const choc::value::ValueView &args);
	std::string startListening(const choc::value::ValueView &args);
	std::string publish(const std::string &command, const choc::value::ValueView &args);
	void finishUpload();
	void push(uint8_t kind, uint64_t generation, uint32_t index, double value);

	// ---- audio thread ----
	bool startProcessing();
	void stopProcessing();
	void reset();
	clap_process_status process(const clap_process *p);
	void flush(const clap_input_events *in, const clap_output_events *out); // or main thread while inactive
	void takePending();
	void collect(const clap_input_events *in, const clap_output_events *out, bool notes);
	void sendNote(const clap_event_header *h);
	const clap_event_transport *appTransport(uint32_t frames);

	clap_plugin plugin_;
	const clap_host *host_;
	const clap_host_params *hostParams_ = nullptr;
	const clap_host_state *hostState_ = nullptr;
	const clap_host_gui *hostGui_ = nullptr;
	const Kind home_; // the plugin the DAW inserted
	const bool app_;
	const bool silentOutput_; // clap-wrapper's AU takes the sample rate from an audio output, so a MIDI effect needs one there
	bool hasAudioPort(bool input) const { return input ? home_ == Kind::Effect : home_ != Kind::Midi || silentOutput_; }
	bool hasNotePort(bool input) const { return input ? home_ != Kind::Effect : home_ == Kind::Midi; }
	const std::thread::id mainThread_ = std::this_thread::get_id();
	bool active_ = false;
	double sampleRate_ = 48000;
	uint32_t minFrames_ = 1, maxFrames_ = 4096;

	Patch *playing_ = nullptr; // audio thread's while active
	std::atomic<Patch *> pending_{nullptr}, retired_{nullptr};
	Patch *latest_ = nullptr;  // main thread: the newest patch, playing or pending
	uint64_t generation_ = 0;
	SlotMap slots_;
	std::array<std::atomic<double>, kNumSlots> slotValues_{}; // normalized, also for parameters without a control
	std::string draft_, error_;
	clap_id pumpTimer_ = CLAP_INVALID_ID; // Linux: the host's, for the window
	std::string ui_, view_ = "generic", visual_ = "off", shape_ = "auto"; // State.h
	bool opened_ = false; // the page was shown before
	uint64_t revision_ = 1; // the DAW loaded a state: the page shows its code

	// loading
	struct Job {
		std::string source, name, error;
		std::vector<uint8_t> module;
		std::shared_ptr<plugincircuit::WclapModule> wclap;
	};
	std::thread loader_;
	std::atomic<bool> loaderDone_{false};
	std::unique_ptr<Job> job_, nextJob_; // job_ is the loader's until loaderDone_; nextJob_: newest one waiting

	// UI -> audio. Its reader is whichever thread processes or flushes (never both, by CLAP's rules).
	struct UiEvent {
		enum Kind : uint8_t { Begin, Update, End, NoteOn, NoteOff } kind;
		uint64_t generation;
		uint32_t index; // control or key
		double value;
	};
	choc::fifo::SingleReaderSingleWriterFIFO<UiEvent> uiEvents_, uiNotes_;
	std::array<bool, 128> uiHeld_{}; // main thread

	// audio thread
	bool fadeIn_ = false;
	bool swapNext_ = false; // the last block faded out for a waiting patch
	NoteTable held_; // the keys that are down: a new patch picks them up
	NoteTable sent_; // what a MIDI effect started and hasn't ended
	Preview preview_;
	std::vector<float> previewBuffer_; // allocated in activate()
	clap_event_transport transport_{};
	double beats_ = 0; // the app's song position
	struct EventList {
		std::vector<std::max_align_t> storage; // preallocated
		std::vector<uint32_t> offsets;
		size_t used = 0;
		clap_input_events list;
		EventList();
		void clear() {
			offsets.clear();
			used = 0;
		}
		void add(const clap_event_header *e); // dropped when full
	} events_;
	const clap_output_events *out_ = nullptr; // the DAW's, during process and flush
	clap_output_events innerOut_;
	void innerEvent(const clap_event_header *h);
	void toHost(uint16_t type, uint32_t slot, double value, uint32_t time);
	std::array<std::atomic<float>, 2> peak_{};
	std::atomic<uint32_t> tail_{0};
	// the newest output, mono, for the live view. Written over without waiting: a picture may hold a few samples that are
	// newer than the rest.
	static constexpr uint32_t kScope = 2048;
	std::array<std::atomic<float>, 2 * kScope> scope_{};
	std::atomic<uint32_t> scopeAt_{0}; // samples written so far
	void show(const clap_audio_buffer *out, uint32_t frames);
	std::atomic<bool> songPlays_{false}; // what the host last said, for agents
	std::atomic<double> songTempo_{0};   // 0: it didn't say

	// a recording for an agent: main -> audio through listenIn_, back through listenOut_ when full
	std::atomic<Recording *> listenIn_{nullptr}, listenOut_{nullptr};
	Recording *recording_ = nullptr; // audio thread
	void record(const clap_audio_buffer *out, uint32_t frames);
	struct Listening {
		std::chrono::steady_clock::time_point release, giveUp;
		std::vector<uint32_t> keys;
	};
	std::optional<Listening> listening_; // main thread
	bool recorderBusy_ = false;          // main thread: a recording is out

	std::unique_ptr<Upload> upload_;
	std::optional<choc::value::Value> published_; // how an export or upload went, for the page's next poll
	std::string publishedUrl_;
	std::unique_ptr<Editor> editor_;
	std::unique_ptr<AgentServer> agent_;              // while the window is open: only the page can compile
	std::optional<choc::value::Value> agentForPage_;  // the page's part of a request, fetched by its next poll
};

} // namespace breadboard
