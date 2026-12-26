#pragma once
// What the page needs besides a patch that plays: saving or uploading it as a plugin, and AI agents who read, change and
// hear it. Breadboard and Plugin Circuit's Build view both have one.
#include "AgentServer.h"
#include "Listen.h"
#include "PageWindow.h"
#include "Upload.h"

#include <choc/containers/choc_Value.h>
#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace breadboard {

class Workbench {
public:
	struct Instance { // the plugin around it, main thread
		virtual choc::value::Value describe() const = 0;                                    // what runs here, for agents
		virtual std::string turn(const std::string &control, std::optional<double> value) = 0; // nothing: its default. "" or an error
		virtual void play(uint32_t key, bool on) = 0;
		virtual bool takesNotes() const = 0;
		virtual std::string pageAway() const { return {}; } // why the page can't answer now, "" if it can

	protected:
		~Instance() = default;
	};

	Workbench(Instance &instance, const clap_host *host) : instance_(instance), host_(host) {}
	~Workbench(); // the audio thread is gone

	// ---- main thread ----
	void open(PageWindow *window); // the page is there: agents may come. Again is fine
	void close();                  // before `window` goes
	bool request(const std::string &command, const choc::value::ValueView &args); // false: not one of ours
	void addTo(choc::value::Value &poll); // news for the page
	void serveAgent();
	void setAudio(bool runs, double sampleRate) { runs_ = runs, sampleRate_ = sampleRate; }
	static choc::value::Value publisher(); // who published last

	// ---- audio thread ----
	void beginBlock() {
		if (!recording_) recording_ = listenIn_.exchange(nullptr, std::memory_order_acquire);
	}
	void sent(int key, float velocity, uint32_t time); // a note, by a MIDI effect
	void endBlock(const float *const *out, uint32_t channels, uint32_t frames); // `out` nullptr: there is no audio

private:
	std::string publish(const std::string &command, const choc::value::ValueView &args);
	void finishUpload();
	void takeScreenshot(const choc::value::ValueView &area);
	std::string startListening(const choc::value::ValueView &args);
	void finishListening();
	void fail(const std::string &why);

	Instance &instance_;
	const clap_host *host_;
	PageWindow *window_ = nullptr;
	bool runs_ = false;
	double sampleRate_ = 48000;

	std::unique_ptr<Upload> upload_;
	std::optional<choc::value::Value> published_; // how an export or upload went, for the page's next poll
	std::string publishedUrl_;

	std::unique_ptr<AgentServer> agent_;             // while the page is there: only it can compile
	std::optional<choc::value::Value> agentForPage_; // the page's part of a request, fetched by its next poll

	// a recording for an agent: main -> audio through listenIn_, back through listenOut_ when full
	std::atomic<Recording *> listenIn_{nullptr}, listenOut_{nullptr};
	Recording *recording_ = nullptr; // audio thread
	struct Listening {
		std::chrono::steady_clock::time_point release, giveUp;
		std::vector<uint32_t> keys;
	};
	std::optional<Listening> listening_;
	bool recorderBusy_ = false; // a recording is out
};

} // namespace breadboard
