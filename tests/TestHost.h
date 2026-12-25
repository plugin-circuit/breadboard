#pragma once
// A small CLAP host for the tests: loads the built plugin and runs its audio on a thread of its own, recording it.
#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <algorithm>
#include <cmath>
#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#	include <timeapi.h>
#	pragma comment(lib, "winmm")
#else
#	include <dlfcn.h>
#	include <execinfo.h>
#	include <pthread.h>
#endif

// Plugin Circuit's test of its Build view uses this host too
#ifndef TEST_BINARY
#	define TEST_BINARY "Breadboard"
#	define TEST_PLUGIN_ID "studio.plugincircuit.breadboard."
#endif

inline std::atomic<int> audioAllocations{0};
inline void *firstStack[40];
inline int firstStackSize = 0;
#if defined(_WIN32) // not watched there
inline void nowProcessing(int, bool) {}
inline void countAudioAllocations() {}
#else
inline std::atomic<pthread_t> processing[4]; // one per host: the thread inside process(); not a thread_local, whose first use allocates
inline void nowProcessing(int number, bool on) { processing[number] = on ? pthread_self() : pthread_t{}; }
inline void allocated() {
	for (auto &thread : processing)
		if (thread.load() == pthread_self()) {
			if (audioAllocations++ == 0) firstStackSize = backtrace(firstStack, 40);
			return;
		}
}
#	if defined(__APPLE__)
// macOS calls this for every allocation in the process: how we see one on the audio thread
extern "C" void (*malloc_logger)(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
inline void countAudioAllocations() {
	malloc_logger = [](uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
		if (type & 2) allocated(); // 2: an allocation (4: a free)
	};
}
#	else
// glibc lets a program replace malloc for everything it loads; each test is one source file, so this may be here
inline std::atomic<bool> counting{false};
extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void *__libc_realloc(void *, size_t);
void *malloc(size_t n) {
	if (counting) allocated();
	return __libc_malloc(n);
}
void *calloc(size_t n, size_t size) {
	if (counting) allocated();
	return __libc_calloc(n, size);
}
void *realloc(void *p, size_t n) {
	if (counting) allocated();
	return __libc_realloc(p, n);
}
}
inline void countAudioAllocations() {
	backtrace(firstStack, 1); // it loads a library the first time
	counting = true;
}
#	endif
#endif

// Each audio thread gets them once: wclap-bridge's thread_local, which the system allocates on the thread's first call into
// a WCLAP. glibc may make its list of such blocks longer first.
#if defined(__linux__)
inline constexpr int kPerThread = 2;
#else
inline constexpr int kPerThread = 1;
#endif
inline int audioThreads = 0;
inline void checkAudioAllocations() {
	if (audioAllocations <= kPerThread * audioThreads) return;
	std::fprintf(stderr, "FAILED: %d allocations on %d audio threads, the first:\n", audioAllocations.load(), audioThreads);
#if !defined(_WIN32)
	backtrace_symbols_fd(firstStack, firstStackSize, 2);
#endif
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
	uint32_t askedWidth = 0, askedHeight = 0; // by the plugin's window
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
#if defined(_WIN32)
			HMODULE lib = LoadLibraryA(bundle.c_str());
			CHECK(lib, "error %lu", GetLastError());
			auto *e = (const clap_plugin_entry *)GetProcAddress(lib, "clap_entry");
#else
#	if defined(__APPLE__)
			void *lib = dlopen((bundle + "/Contents/MacOS/" TEST_BINARY).c_str(), RTLD_NOW);
#	else
			void *lib = dlopen(bundle.c_str(), RTLD_NOW);
#	endif
			CHECK(lib, "%s", dlerror());
			auto *e = (const clap_plugin_entry *)dlsym(lib, "clap_entry");
#endif
			CHECK(e && e->init(bundle.c_str()));
			return e;
		}();
		return loaded;
	}

	// the host's timers (clap.timer-support), all at 60 Hz
	struct Timer {
		TestHost *host;
		clap_id id;
	};
	static inline std::vector<Timer> timers;
	static void runTimers() {
		static auto last = std::chrono::steady_clock::now();
		if (std::chrono::steady_clock::now() - last < std::chrono::milliseconds(16)) return;
		last = std::chrono::steady_clock::now();
		for (const auto &t : std::vector<Timer>(timers))
			if (const auto *ext = (const clap_plugin_timer_support *)t.host->plugin->get_extension(t.host->plugin, CLAP_EXT_TIMER_SUPPORT)) ext->on_timer(t.host->plugin, t.id);
	}

	const std::string kind; // synth, fx or midi, or app: the synth as the standalone app runs it
	TestHost(const std::string &bundle, const std::string &kindOfPlugin) : kind(kindOfPlugin) {
		const bool app = kind == "app";
		static constexpr clap_host_params hostParams = {
			.rescan = [](const clap_host *h, clap_param_rescan_flags) { ++of(h).rescans; },
			.clear = [](const clap_host *, clap_id, clap_param_clear_flags) {},
			.request_flush = [](const clap_host *) {},
		};
		static constexpr clap_host_gui hostGui = {
			.resize_hints_changed = [](const clap_host *) {},
			.request_resize = [](const clap_host *h, uint32_t w, uint32_t height) { // answered later, as REAPER does
				of(h).askedWidth = w, of(h).askedHeight = height;
				return true;
			},
			.request_show = [](const clap_host *) { return false; },
			.request_hide = [](const clap_host *) { return false; },
			.closed = [](const clap_host *, bool) {},
		};
		static constexpr clap_host_timer_support hostTimers = {
			.register_timer = [](const clap_host *h, uint32_t, clap_id *id) {
				static clap_id next = 0;
				timers.push_back({&of(h), *id = next++});
				return true;
			},
			.unregister_timer = [](const clap_host *, clap_id id) {
				timers.erase(std::remove_if(timers.begin(), timers.end(), [&](const Timer &t) { return t.id == id; }), timers.end());
				return true;
			},
		};
		host = {CLAP_VERSION_INIT, this, app ? "CLAP-Wrapper-As-Standalone" : "test", "test", "", "1",
		        [](const clap_host *, const char *id) -> const void * { return !std::strcmp(id, CLAP_EXT_PARAMS) ? (const void *)&hostParams : !std::strcmp(id, CLAP_EXT_GUI) ? (const void *)&hostGui : !std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) ? &hostTimers : nullptr; },
		        [](const clap_host *) {}, [](const clap_host *) {}, [](const clap_host *h) { of(h).callback = true; }};
		auto *factory = (const clap_plugin_factory *)entry(bundle)->get_factory(CLAP_PLUGIN_FACTORY_ID);
		plugin = factory->create_plugin(factory, &host, (TEST_PLUGIN_ID + (app ? "synth" : kind)).c_str());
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
#if defined(_WIN32)
		timeBeginPeriod(1);
#endif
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
			nowProcessing(number, true);
			plugin->process(plugin, &p);
			nowProcessing(number, false);
			{
				std::lock_guard lock(mutex);
				sent.insert(sent.end(), s.begin(), s.end());
				position += kFrames;
				if (recorded.size() + kFrames <= recorded.capacity()) recorded.insert(recorded.end(), out[0], out[0] + kFrames);
			}
#if defined(_WIN32) // its shortest sleep is a millisecond or two, and only after asking
			if (position / kFrames % 8 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
#else
			std::this_thread::sleep_for(std::chrono::microseconds(200));
#endif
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
