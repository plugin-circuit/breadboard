#pragma once
// A small CLAP host for the tests: loads the built plugin and runs its audio on a thread of its own, recording it.
#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// macOS calls this for every allocation in the process: how we see one on the audio thread
extern "C" void (*malloc_logger)(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
inline std::atomic<pthread_t> processing[4]; // one per host: the thread inside process(); not a thread_local, whose first use allocates
inline std::atomic<int> audioAllocations{0};
inline void *firstStack[40];
inline int firstStackSize = 0;
inline void countAudioAllocations() {
	malloc_logger = [](uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
		if (!(type & 2)) return; // 2: an allocation (4: a free)
		for (auto &thread : processing)
			if (thread.load() == pthread_self()) {
				if (audioAllocations++ == 0) firstStackSize = backtrace(firstStack, 40);
				return;
			}
	};
}

// Each audio thread gets one: wclap-bridge's thread_local, which macOS allocates on the thread's first call into a WCLAP.
inline int audioThreads = 0;
inline void checkAudioAllocations() {
	if (audioAllocations <= audioThreads) return;
	std::fprintf(stderr, "FAILED: %d allocations on %d audio threads, the first:\n", audioAllocations.load(), audioThreads);
	backtrace_symbols_fd(firstStack, firstStackSize, 2);
	std::_Exit(1);
}

#define CHECK(ok, ...)                                                                                                 \
	do {                                                                                                               \
		if (!(ok)) {                                                                                                   \
			std::fprintf(stderr, "FAILED %s:%d: %s  ", __FILE__, __LINE__, #ok);                                       \
			std::fprintf(stderr, "" __VA_ARGS__);                                                                      \
			std::fprintf(stderr, "\n");                                                                                \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (0)

struct TestHost {
	static constexpr double kRate = 48000;
	static constexpr uint32_t kFrames = 64;

	static inline int created = 0;
	const int number = created++ % 4;
	clap_host host{};
	const clap_plugin *plugin = nullptr;
	const clap_plugin_state *state = nullptr;
	const clap_plugin_params *params = nullptr;
	std::atomic<bool> callback{false};
	std::atomic<int> rescans{0}, valuesOut{0}, gestures{0};

	std::thread audio;
	std::atomic<bool> run{false};
	std::mutex mutex; // the test's own hand-over; the plugin is called outside it
	std::vector<clap_event_note> notes;
	std::vector<clap_event_param_value> values;
	std::vector<float> recorded;
	std::atomic<float> input{0};
	std::atomic<bool> playing{false}; // the song runs, at 120 BPM
	struct Sent {
		size_t at; // in samples since start()
		int key;
		bool on;
	};
	std::vector<Sent> sent; // notes the plugin sent, under `mutex`

	static const clap_plugin_entry *entry(const std::string &bundle) {
		static const clap_plugin_entry *loaded = [&] {
			void *lib = dlopen((bundle + "/Contents/MacOS/Breadboard").c_str(), RTLD_NOW);
			CHECK(lib, "%s", dlerror());
			auto *e = (const clap_plugin_entry *)dlsym(lib, "clap_entry");
			CHECK(e && e->init(bundle.c_str()));
			return e;
		}();
		return loaded;
	}

	const std::string kind; // synth, fx or midi, or app: the synth as the standalone app runs it
	TestHost(const std::string &bundle, const std::string &kindOfPlugin) : kind(kindOfPlugin) {
		const bool app = kind == "app";
		static constexpr clap_host_params hostParams = {
			.rescan = [](const clap_host *h, clap_param_rescan_flags) { ++of(h).rescans; },
			.clear = [](const clap_host *, clap_id, clap_param_clear_flags) {},
			.request_flush = [](const clap_host *) {},
		};
		host = {CLAP_VERSION_INIT, this, app ? "CLAP-Wrapper-As-Standalone" : "test", "test", "", "1",
		        [](const clap_host *, const char *id) -> const void * { return !std::strcmp(id, CLAP_EXT_PARAMS) ? &hostParams : nullptr; },
		        [](const clap_host *) {}, [](const clap_host *) {}, [](const clap_host *h) { of(h).callback = true; }};
		auto *factory = (const clap_plugin_factory *)entry(bundle)->get_factory(CLAP_PLUGIN_FACTORY_ID);
		plugin = factory->create_plugin(factory, &host, ("studio.plugincircuit.breadboard." + (app ? "synth" : kind)).c_str());
		CHECK(plugin && plugin->init(plugin));
		state = (const clap_plugin_state *)plugin->get_extension(plugin, CLAP_EXT_STATE);
		params = (const clap_plugin_params *)plugin->get_extension(plugin, CLAP_EXT_PARAMS);
	}
	static TestHost &of(const clap_host *h) { return *static_cast<TestHost *>(h->host_data); }
	~TestHost() {
		stop();
		plugin->destroy(plugin);
	}

	void start() {
		CHECK(plugin->activate(plugin, kRate, 1, kFrames));
		recorded.reserve(size_t(kRate) * 120);
		run = true;
		++audioThreads;
		audio = std::thread([this] { audioLoop(); });
	}
	void stop() {
		if (!audio.joinable()) return;
		run = false;
		audio.join();
		plugin->deactivate(plugin);
	}
	void audioLoop() {
		float in[2][kFrames], out[2][kFrames];
		float *ins[] = {in[0], in[1]}, *outs[] = {out[0], out[1]};
		std::vector<clap_event_note> n;
		std::vector<clap_event_param_value> v;
		std::vector<const clap_event_header *> events;
		std::vector<Sent> s;
		s.reserve(1024);
		size_t position = 0;
		n.reserve(64), v.reserve(64), events.reserve(128);
		plugin->start_processing(plugin);
		while (run) {
			n.clear(), v.clear(), events.clear();
			{
				std::lock_guard lock(mutex);
				n.insert(n.end(), notes.begin(), notes.end());
				v.insert(v.end(), values.begin(), values.end());
				notes.clear(), values.clear();
			}
			for (auto &e : v) events.push_back(&e.header);
			for (auto &e : n) events.push_back(&e.header);
			for (auto &channel : in) std::fill_n(channel, kFrames, input.load());
			clap_audio_buffer inBuffer{ins, nullptr, 2, 0, 0}, outBuffer{outs, nullptr, 2, 0, 0};
			const clap_input_events inEvents{&events,
			                                 [](const clap_input_events *l) { return uint32_t(((decltype(events) *)l->ctx)->size()); },
			                                 [](const clap_input_events *l, uint32_t i) { return (*(decltype(events) *)l->ctx)[i]; }};
			s.clear();
			struct Out {
				TestHost *self;
				std::vector<Sent> &sent;
				size_t position;
			} outContext{this, s, position};
			const clap_output_events outEvents{&outContext, [](const clap_output_events *l, const clap_event_header *h) {
				                                   auto &o = *(Out *)l->ctx;
				                                   auto *self = o.self;
				                                   if ((h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF) && o.sent.size() < 1024)
					                                   o.sent.push_back({o.position + h->time, ((const clap_event_note *)h)->key, h->type == CLAP_EVENT_NOTE_ON});
				                                   if (h->type == CLAP_EVENT_PARAM_VALUE) ++self->valuesOut;
				                                   if (h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN) ++self->gestures;
				                                   return true;
			                                   }};
			const bool fx = kind == "fx", midi = kind == "midi";
			clap_event_transport transport{};
			transport.header = {sizeof(transport), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
			transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_IS_PLAYING;
			transport.tempo = 120;
			transport.song_pos_beats = clap_beattime(double(position) / kRate * 2 * CLAP_BEATTIME_FACTOR);
			if (midi) std::memset(out, 0, sizeof(out));
			clap_process p{-1, kFrames, playing ? &transport : nullptr, fx ? &inBuffer : nullptr, midi ? nullptr : &outBuffer, fx ? 1u : 0u, midi ? 0u : 1u, &inEvents, &outEvents};
			processing[number] = pthread_self();
			plugin->process(plugin, &p);
			processing[number] = nullptr;
			{
				std::lock_guard lock(mutex);
				sent.insert(sent.end(), s.begin(), s.end());
				position += kFrames;
				if (recorded.size() + kFrames <= recorded.capacity()) recorded.insert(recorded.end(), out[0], out[0] + kFrames);
			}
			std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
		plugin->stop_processing(plugin);
	}

	// main thread
	void idle() {
		if (callback.exchange(false)) plugin->on_main_thread(plugin);
	}
	// the next `frames` the plugin plays
	std::vector<float> record(size_t frames) {
		size_t from;
		{
			std::lock_guard lock(mutex);
			from = recorded.size();
		}
		for (int i = 0; i < 20000; ++i) {
			idle();
			{
				std::lock_guard lock(mutex);
				if (recorded.size() >= from + frames) return {recorded.begin() + long(from), recorded.begin() + long(from + frames)};
			}
			std::this_thread::sleep_for(std::chrono::microseconds(500));
		}
		CHECK(false, "the audio thread hangs");
	}
	size_t position() {
		std::lock_guard lock(mutex);
		return recorded.size();
	}
	std::vector<float> since(size_t from) {
		std::lock_guard lock(mutex);
		return {recorded.begin() + long(from), recorded.end()};
	}
	std::vector<Sent> takeSent() {
		std::lock_guard lock(mutex);
		return std::exchange(sent, {});
	}
	void note(int key, bool on) {
		clap_event_note e{};
		e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, uint16_t(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
		e.note_id = -1;
		e.key = int16_t(key);
		e.velocity = 1;
		std::lock_guard lock(mutex);
		notes.push_back(e);
	}
	void automate(clap_id id, double value) {
		clap_event_param_value e{};
		e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
		e.param_id = id;
		e.note_id = e.port_index = e.channel = e.key = -1;
		e.value = value;
		std::lock_guard lock(mutex);
		values.push_back(e);
	}
	int paramNamed(const char *name) {
		for (uint32_t i = 0; i < params->count(plugin); ++i) {
			clap_param_info info{};
			params->get_info(plugin, i, &info);
			if (!std::strcmp(info.name, name)) return int(info.id);
		}
		return -1;
	}
	std::vector<uint8_t> save() {
		std::vector<uint8_t> out;
		const clap_ostream s{&out, [](const clap_ostream *o, const void *data, uint64_t size) -> int64_t {
			                     auto *p = (const uint8_t *)data;
			                     ((std::vector<uint8_t> *)o->ctx)->insert(((std::vector<uint8_t> *)o->ctx)->end(), p, p + size);
			                     return int64_t(size);
		                     }};
		CHECK(state->save(plugin, &s));
		return out;
	}
	bool load(const std::vector<uint8_t> &data) {
		struct Ctx {
			const std::vector<uint8_t> &data;
			size_t at;
		} ctx{data, 0};
		const clap_istream s{&ctx, [](const clap_istream *i, void *to, uint64_t size) -> int64_t {
			                     auto &c = *(Ctx *)i->ctx;
			                     const auto n = std::min<uint64_t>(size, c.data.size() - c.at);
			                     std::memcpy(to, c.data.data() + c.at, n);
			                     c.at += n;
			                     return int64_t(n);
		                     }};
		return state->load(plugin, &s);
	}
};

inline float peak(const std::vector<float> &x) {
	float p = 0;
	for (float v : x) p = std::max(p, std::abs(v));
	return p;
}
inline double frequency(const std::vector<float> &x) {
	int crossings = 0;
	for (size_t i = 1; i < x.size(); ++i) crossings += x[i - 1] < 0 && x[i] >= 0;
	return crossings * TestHost::kRate / double(x.size());
}
