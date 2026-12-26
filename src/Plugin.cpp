#include "Plugin.h"

#include "Platform.h"

#include "core/Util.h"

#include <choc/memory/choc_Base64.h>
#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace breadboard {

using namespace plugincircuit;

namespace {

const char *const synthFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr};
const char *const fxFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, nullptr};
const char *const midiFeatures[] = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, nullptr};

const char *nameOf(Kind kind) { return kind == Kind::Synth ? "synth" : kind == Kind::Effect ? "effect" : "midi"; }

// clap-wrapper's standalone, whose window has no track around it
bool isApp(const clap_host *host) { return host->name && !std::strcmp(host->name, "CLAP-Wrapper-As-Standalone"); }

// the bundle this code runs from: the host's name is the DAW's there
bool isAudioUnit() { return platform::binary().parent_path().parent_path().parent_path().extension() == ".component"; }

// who publishes, kept for the next time
std::filesystem::path publisherFile() { return Paths::root() / "breadboard" / "publisher.json"; }

constexpr clap_plugin_descriptor describe(const char *id, const char *name, const char *text, const char *const *features) {
	return {CLAP_VERSION_INIT, id, name, "Plugin Circuit", "", "", "", BREADBOARD_VERSION, text, features};
}

constexpr float kCeiling = 2.0f; // +6 dBFS: feedback gone wrong while live coding stays bearable

} // namespace

const clap_plugin_descriptor Plugin::descriptors[3] = {
	describe("studio.plugincircuit.breadboard.synth", "Breadboard", "Write an instrument in Faust and play it", synthFeatures),
	describe("studio.plugincircuit.breadboard.fx", "Breadboard FX", "Write an effect in Faust and hear it", fxFeatures),
	describe("studio.plugincircuit.breadboard.midi", "Breadboard MIDI", "Write a MIDI effect in Faust and play through it", midiFeatures),
};

// ---- lifetime ---------------------------------------------------------------------------------------------------

Plugin::Plugin(const clap_host *host, Kind home) : host_(host), home_(home), app_(home == Kind::Synth && isApp(host)), silentOutput_(home == Kind::Midi && isAudioUnit()) {
	plugin_ = vtable();
	plugin_.desc = &descriptors[size_t(home)];
	plugin_.plugin_data = this;
	slots_.fill(kNoControl);
	uiEvents_.reset(1024);
	uiNotes_.reset(256);
	innerOut_ = {.ctx = this, .try_push = [](const clap_output_events *l, const clap_event_header *h) {
		             static_cast<Plugin *>(l->ctx)->innerEvent(h);
		             return true;
	             }};
}

Plugin::~Plugin() {
	agent_.reset();
	editor_.reset();
	delete listenIn_.exchange(nullptr);
	delete listenOut_.exchange(nullptr);
	delete recording_;
	if (loader_.joinable()) loader_.join();
	delete pending_.exchange(nullptr);
	delete retired_.exchange(nullptr);
	delete playing_;
}

bool Plugin::init() {
	hostParams_ = (const clap_host_params *)host_->get_extension(host_, CLAP_EXT_PARAMS);
	hostState_ = (const clap_host_state *)host_->get_extension(host_, CLAP_EXT_STATE);
	hostGui_ = (const clap_host_gui *)host_->get_extension(host_, CLAP_EXT_GUI);
	return true;
}

bool Plugin::activate(double sampleRate, uint32_t minFrames, uint32_t maxFrames) {
	sampleRate_ = sampleRate;
	minFrames_ = minFrames;
	maxFrames_ = maxFrames;
	if (app_) previewBuffer_.resize(maxFrames);
	preview_.setSampleRate(sampleRate);
	if (playing_ && !playing_->inner->activate(sampleRate, minFrames, maxFrames)) {
		error_ = "The patch couldn't start";
		return false;
	}
	active_ = true;
	return true;
}

void Plugin::deactivate() {
	active_ = false;
	swapNext_ = false;
	delete retired_.exchange(nullptr);
	if (auto *next = pending_.exchange(nullptr)) {
		delete playing_;
		playing_ = next;
	}
	if (playing_) playing_->inner->deactivate();
}

InnerHostCallbacks Plugin::callbacks() {
	InnerHostCallbacks c;
	c.isMainThread = [this] { return std::this_thread::get_id() == mainThread_; };
	c.isAudioThread = [this] { return std::this_thread::get_id() != mainThread_; };
	c.requestCallback = [this] { host_->request_callback(host_); };
	c.requestProcess = [this] { host_->request_process(host_); };
	return c;
}

// ---- loading ----------------------------------------------------------------------------------------------------

void Plugin::startLoad(std::string source, std::string name, std::vector<uint8_t> module) {
	auto job = std::make_unique<Job>();
	job->source = std::move(source);
	job->name = std::move(name);
	job->module = std::move(module);
	if (job_) {
		nextJob_ = std::move(job);
		return;
	}
	if (loader_.joinable()) loader_.join();
	job_ = std::move(job);
	loaderDone_ = false;
	loader_ = std::thread([this, j = job_.get()] {
		j->wclap = openModule(j->module, j->error);
		loaderDone_.store(true, std::memory_order_release);
		host_->request_callback(host_);
	});
}

void Plugin::housekeeping() {
	delete retired_.exchange(nullptr, std::memory_order_acquire);
	if (latest_) latest_->inner->onMainThread();
	if (!job_ || !loaderDone_.load(std::memory_order_acquire)) return;
	loader_.join();
	const auto job = std::move(job_);
	if (nextJob_) {
		auto next = std::move(nextJob_);
		startLoad(std::move(next->source), std::move(next->name), std::move(next->module));
		return;
	}
	error_ = job->error;
	if (job->wclap)
		if (auto patch = Patch::build(job->wclap, callbacks(), slots_, latest_, nullptr, error_)) {
			patch->source = job->source;
			patch->name = job->name;
			patch->module = std::move(job->module);
			publish(std::move(patch));
			if (hostState_) hostState_->mark_dirty(host_);
		}
}

void Plugin::publish(std::unique_ptr<Patch> patch) {
	if (active_ && !patch->inner->activate(sampleRate_, minFrames_, maxFrames_)) {
		error_ = "The patch couldn't start";
		return;
	}
	patch->generation = ++generation_;
	for (uint32_t s = 0; s < kNumSlots; ++s)
		if (const int i = patch->slots[s]; i >= 0) slotValues_[s] = patch->controls[size_t(i)].toNormalized(patch->values[size_t(i)]);
	tail_ = patch->tail;
	latest_ = patch.get();
	if (active_) {
		delete pending_.exchange(patch.release(), std::memory_order_acq_rel); // one the audio thread never saw
		host_->request_process(host_);
	} else {
		delete playing_;
		playing_ = patch.release();
	}
	if (hostParams_) hostParams_->rescan(host_, CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
}

// ---- state ------------------------------------------------------------------------------------------------------

bool Plugin::save(const clap_ostream *stream) {
	SavedState s;
	s.draft = draft_;
	s.ui = ui_;
	s.view = view_;
	s.visual = visual_;
	s.shape = shape_;
	s.slots = slots_;
	for (uint32_t i = 0; i < kNumSlots; ++i) s.values[i] = slotValues_[i];
	if (latest_) {
		s.source = latest_->source;
		s.name = latest_->name;
		s.module = latest_->module;
		if (!latest_->inner->saveState(s.inner)) return false;
	}
	return writeState(s, stream);
}

bool Plugin::load(const clap_istream *stream) {
	auto s = readState(stream);
	if (!s) return false;
	std::unique_ptr<Patch> patch;
	SlotMap slots = s->slots;
	if (!s->module.empty()) {
		// opened here, not on the loader: an offline render may start right after this returns
		std::string error;
		auto wclap = openModule(s->module, error);
		if (wclap) patch = Patch::build(wclap, callbacks(), slots, nullptr, &s->inner, error);
		if (!patch) {
			error_ = error;
			return false;
		}
	}
	// a load still running belongs to the state before this one
	if (job_) {
		loader_.join();
		job_.reset();
		nextJob_.reset();
	}
	draft_ = s->draft;
	ui_ = s->ui;
	view_ = s->view;
	visual_ = s->visual;
	shape_ = s->shape;
	slots_ = slots;
	error_.clear();
	++revision_;
	for (uint32_t i = 0; i < kNumSlots; ++i) slotValues_[i] = s->values[i];
	if (patch) {
		patch->source = s->source;
		patch->name = s->name;
		patch->module = std::move(s->module);
		publish(std::move(patch));
	} else if (hostParams_) {
		hostParams_->rescan(host_, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
	}
	return true;
}

// ---- parameters -------------------------------------------------------------------------------------------------

bool Plugin::paramInfo(uint32_t index, clap_param_info *info) const {
	if (index >= kNumSlots) return false;
	*info = {};
	info->id = index;
	info->flags = CLAP_PARAM_IS_AUTOMATABLE;
	info->max_value = 1;
	const int i = latest_ ? latest_->slots[index] : -1;
	if (i >= 0) {
		std::snprintf(info->name, sizeof(info->name), "%s", latest_->controls[size_t(i)].name.c_str());
		std::snprintf(info->module, sizeof(info->module), "%s", latest_->controls[size_t(i)].group.c_str());
	} else {
		std::snprintf(info->name, sizeof(info->name), "Control %u", index + 1);
	}
	return true;
}

double Plugin::paramValue(uint32_t slot) const { return slotValues_[slot].load(std::memory_order_relaxed); }

bool Plugin::paramText(uint32_t slot, double value, char *out, uint32_t size) const {
	const int i = latest_ ? latest_->slots[slot] : -1;
	if (i < 0) {
		std::snprintf(out, size, "%.3f", value);
	} else {
		const auto &c = latest_->controls[size_t(i)];
		std::snprintf(out, size, "%s", latest_->inner->paramText(c.id, c.toInner(value)).c_str());
	}
	return true;
}

bool Plugin::paramFromText(uint32_t slot, const char *text, double *value) const {
	char *end = nullptr;
	const double v = std::strtod(text, &end);
	if (end == text || !std::isfinite(v)) return false;
	const int i = latest_ ? latest_->slots[slot] : -1;
	*value = i < 0 ? std::clamp(v, 0.0, 1.0) : latest_->controls[size_t(i)].toNormalized(v);
	return true;
}

// ---- the page ---------------------------------------------------------------------------------------------------

void Plugin::push(uint8_t kind, uint64_t generation, uint32_t index, double value) {
	const UiEvent e{UiEvent::Kind(kind), generation, index, value};
	if (kind >= UiEvent::NoteOn) {
		uiNotes_.push(e);
		host_->request_process(host_);
	} else {
		uiEvents_.push(e);
		if (hostParams_) hostParams_->request_flush(host_);
	}
}

void Plugin::releaseNotes() {
	for (uint32_t key = 0; key < 128; ++key)
		if (std::exchange(uiHeld_[key], false)) push(UiEvent::NoteOff, 0, key, 0);
}

// ---- export and upload ------------------------------------------------------------------------------------------

static choc::value::Value publisher() {
	try {
		std::ifstream in(publisherFile());
		if (in) return choc::json::parse(std::string(std::istreambuf_iterator<char>(in), {}));
	} catch (const std::exception &) {
	}
	return choc::value::createObject({});
}

std::string Plugin::publish(const std::string &command, const choc::value::ValueView &args) {
	auto text = [&](const char *name) { return args[name].getWithDefault<std::string>(""); };
	std::vector<uint8_t> bundle;
	if (!choc::base64::decodeToContainer(bundle, text("bundle")) || bundle.empty()) return "The plugin didn't arrive whole";
	if (!editor_) return "The window is closed";

	std::error_code ec;
	std::filesystem::create_directories(publisherFile().parent_path(), ec);
	std::ofstream(publisherFile()) << choc::json::toString(choc::value::createObject({}, "author", text("author"), "user", text("user")));

	if (command == "export") {
		editor_->saveFile(text("fileName"), std::move(bundle), [this](const std::string &error, const std::string &path) {
			published_ = choc::value::createObject({}, "error", error, "path", path);
		});
	} else {
		if (upload_) return "An upload is still running";
		upload_ = Upload::start({Paths::apiBase(), text("user"), text("meta"), std::move(bundle)});
	}
	return {};
}

void Plugin::finishUpload() {
	if (!upload_) return;
	const auto result = upload_->take();
	if (!result) return;
	upload_.reset();
	std::string error, id;
	if (result->status == 0) {
		error = "Plugin Circuit doesn't answer at " + Paths::apiBase() + ": " + result->body;
	} else {
		try {
			const auto body = choc::json::parse(result->body);
			if (result->status == 201) id = body["plugins"][0]["id"].toString();
			else error = body["error"].getWithDefault<std::string>("");
		} catch (const std::exception &) {
		}
		if (id.empty() && error.empty()) error = "Plugin Circuit answered with status " + std::to_string(result->status);
	}
	if (error.empty()) publishedUrl_ = Paths::apiBase() + "/plugins/" + urlEncode(id);
	published_ = choc::value::createObject({}, "error", error, "url", error.empty() ? publishedUrl_ : std::string());
}

choc::value::Value Plugin::request(const std::string &command, const choc::value::ValueView &args) {
	auto text = [&](const char *name) { return args[name].getWithDefault<std::string>(""); };
	auto number = [&](const char *name) { return args[name].getWithDefault<double>(0); };

	if (command == "poll") return poll(args);
	if (command == "hello") {
		return choc::value::createObject({}, "home", std::string(nameOf(home_)), "app", app_, "firstTime", !std::exchange(opened_, true), "source", draft_, "interface", describeInterface(), "helper", platform::text(platform::helper()), "compiled",
		                                 latest_ ? latest_->source : std::string(), "revision", int64_t(revision_), "version",
		                                 std::string(BREADBOARD_VERSION), "api", Paths::apiBase(), "publisher", publisher());
	}
	if (command == "export" || command == "upload") {
		if (const auto why = publish(command, args); !why.empty()) published_ = choc::value::createObject({}, "error", why);
		return {};
	}
	if (command == "openPublished") {
		if (editor_ && !publishedUrl_.empty()) editor_->openInBrowser(publishedUrl_);
		return {};
	}
	if (command == "scope") {
		std::array<float, kScope> samples;
		const auto end = scopeAt_.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < kScope; ++i) samples[i] = scope_[(end - kScope + i) % scope_.size()].load(std::memory_order_relaxed);
		return choc::value::createObject({}, "samples", choc::base64::encodeToString(samples.data(), sizeof(samples)), "sampleRate", sampleRate_);
	}
	if (command == "interface") {
		ui_ = text("ui");
		view_ = text("view");
		visual_ = text("visual");
		shape_ = text("shape");
		if (hostState_) hostState_->mark_dirty(host_);
	} else if (command == "screenshot") {
		takeScreenshot(args);
	} else if (command == "draft") {
		draft_ = text("source");
		if (hostState_) hostState_->mark_dirty(host_);
	} else if (command == "load") {
		std::vector<uint8_t> module;
		if (choc::base64::decodeToContainer(module, text("module")) && !module.empty()) {
			draft_ = text("source");
			startLoad(draft_, text("name"), std::move(module));
		} else {
			error_ = "The compiled patch didn't arrive whole";
		}
	} else if (command == "edit") {
		const auto phase = text("phase");
		push(phase == "begin" ? UiEvent::Begin : phase == "end" ? UiEvent::End : UiEvent::Update, uint64_t(number("generation")),
		     uint32_t(number("index")), number("value"));
	} else if (command == "note") {
		const auto key = uint32_t(number("key"));
		const bool on = args["on"].getWithDefault<bool>(false);
		if (key < 128) {
			uiHeld_[key] = on;
			push(on ? UiEvent::NoteOn : UiEvent::NoteOff, 0, key, number("velocity"));
		}
	} else if (command == "agentReply" && agent_) {
		auto answer = describeInstance();
		for (uint32_t i = 0; i < args.size(); ++i) {
			const auto member = args.getObjectMemberAt(i);
			answer.setMember(member.name, member.value);
		}
		agent_->reply(answer);
	}
	return {};
}

// ---- AI agents --------------------------------------------------------------------------------------------------

choc::value::Value Plugin::describeInstance() const {
	auto out = choc::value::createObject({});
	out.addMember("plugin", std::string(plugin_.desc->name));
	out.addMember("kind", std::string(nameOf(latest_ ? latest_->kind : home_)));
	std::vector<Kind> accepted{home_};
	if (app_) accepted = {Kind::Synth, Kind::Effect, Kind::Midi};
	out.addMember("accepts", choc::value::createArray(uint32_t(accepted.size()), [&](uint32_t i) { return std::string(nameOf(accepted[i])); }));
	out.addMember("host", std::string(host_->name ? host_->name : ""));
	out.addMember("running", latest_ ? latest_->name : std::string());
	out.addMember("song", describeSong());
	out.addMember("controls", choc::value::createArray(latest_ ? uint32_t(latest_->controls.size()) : 0, [&](uint32_t i) {
		              const auto &c = latest_->controls[i];
		              return choc::value::createObject({}, "name", c.name, "value", latest_->values[i].load(), "min", c.min, "max", c.max);
	              }));
	return out;
}

choc::value::Value Plugin::describeSong() const {
	return choc::value::createObject({}, "playing", songPlays_.load(std::memory_order_relaxed), "tempo", songTempo_.load(std::memory_order_relaxed));
}

choc::value::Value Plugin::describeInterface() const { return choc::value::createObject({}, "ui", ui_, "view", view_, "visual", visual_, "shape", shape_); }

void Plugin::takeScreenshot(const choc::value::ValueView &area) {
	if (!editor_ || !agent_) return;
	auto number = [&](const char *name) { return area[name].getWithDefault<double>(0); };
	// not called once the window is gone, and the server lives as long as the window
	editor_->snapshot(number("x"), number("y"), number("width"), number("height"), [this](std::vector<uint8_t> png) {
		if (png.empty()) agent_->reply(choc::value::createObject({}, "error", "The window couldn't be captured"));
		else agent_->reply(choc::value::createObject({}, "png", choc::base64::encodeToString(png.data(), png.size())));
	});
}

std::string Plugin::agentControl(const choc::value::ValueView &args) {
	if (!latest_) return "No patch is running";
	const auto name = args["name"].getWithDefault<std::string>("");
	for (uint32_t i = 0; i < latest_->controls.size(); ++i) {
		const auto &c = latest_->controls[i];
		if (c.name != name) continue;
		const double value = std::clamp(args["value"].getWithDefault<double>(c.def), c.min, c.max);
		for (auto kind : {UiEvent::Begin, UiEvent::Update, UiEvent::End}) push(kind, generation_, i, value);
		return {};
	}
	return "There is no control named \"" + name + "\"";
}

std::string Plugin::startListening(const choc::value::ValueView &args) {
	if (!active_) return "The host isn't running audio";
	if (recorderBusy_) return "A recording is still running";
	const double seconds = std::clamp(args["seconds"].getWithDefault<double>(1), 0.2, 10.0);
	auto recording = std::make_unique<Recording>();
	recording->samples.resize(size_t(seconds * sampleRate_));
	const auto now = std::chrono::steady_clock::now();
	const auto after = [&](double s) { return now + std::chrono::milliseconds(int(s * 1000)); };
	listening_ = Listening{after(seconds * 0.7), after(seconds + 3), {}};
	if (const auto notes = args["notes"]; home_ != Kind::Effect && notes.isArray())
		for (uint32_t i = 0; i < std::min(notes.size(), 16u); ++i)
			if (const auto key = notes[i].getWithDefault<int64_t>(-1); key >= 0 && key < 128) {
				listening_->keys.push_back(uint32_t(key));
				uiHeld_[size_t(key)] = true;
				push(UiEvent::NoteOn, 0, uint32_t(key), 0.8);
			}
	recorderBusy_ = true;
	listenIn_.store(recording.release(), std::memory_order_release);
	host_->request_process(host_);
	return {};
}

void Plugin::serveAgent() {
	if (!agent_) return;
	auto fail = [&](const std::string &why) { agent_->reply(choc::value::createObject({}, "error", why)); };

	const std::unique_ptr<Recording> done(listenOut_.exchange(nullptr, std::memory_order_acquire));
	if (done) recorderBusy_ = false;
	if (listening_) {
		const auto now = std::chrono::steady_clock::now();
		const bool over = done || now >= listening_->giveUp;
		if (over || now >= listening_->release)
			for (const auto key : std::exchange(listening_->keys, {}))
				if (std::exchange(uiHeld_[key], false)) push(UiEvent::NoteOff, 0, key, 0);
		if (over) {
			listening_.reset();
			if (done) {
				agent_->reply(analyse(*done, sampleRate_));
			} else {
				if (auto *back = listenIn_.exchange(nullptr)) { // never picked up; else it comes back through listenOut_
					delete back;
					recorderBusy_ = false;
				}
				fail("The host isn't playing audio through this plugin");
			}
		}
	}

	const auto request = agent_->take();
	if (!request || !request->isObject()) return;
	const auto command = (*request)["command"].getWithDefault<std::string>("");
	if (command == "describe") {
		agent_->reply(describeInstance());
	} else if (command == "get" || command == "set" || command == "context" || command == "getUi" || command == "setUi" || command == "screenshot") {
		agentForPage_ = *request;
	} else if (command == "control") {
		const auto why = agentControl(*request);
		if (why.empty()) agent_->reply(choc::value::createObject({}, "ok", true));
		else fail(why);
	} else if (command == "listen") {
		if (const auto why = startListening(*request); !why.empty()) fail(why);
	} else {
		fail("Unknown command");
	}
}

choc::value::Value Plugin::poll(const choc::value::ValueView &args) {
	housekeeping();
	finishUpload();
	auto out = choc::value::createObject({});
	const auto count = latest_ ? uint32_t(latest_->controls.size()) : 0;
	auto value = [&](uint32_t i) { return latest_->values[i].load(std::memory_order_relaxed); };
	out.addMember("generation", int64_t(generation_));
	out.addMember("revision", int64_t(revision_));
	out.addMember("loading", job_ != nullptr);
	out.addMember("song", describeSong());
	out.addMember("error", error_);
	out.addMember("name", latest_ ? latest_->name : std::string());
	out.addMember("peak", choc::value::createArray(2, [&](uint32_t c) { return double(peak_[c].exchange(0, std::memory_order_relaxed)); }));
	out.addMember("values", choc::value::createArray(count, value));
	out.addMember("texts", choc::value::createArray(count, [&](uint32_t i) { return latest_->inner->paramText(latest_->controls[i].id, value(i)); }));
	if (published_) out.addMember("published", *std::exchange(published_, {}));
	if (agentForPage_) out.addMember("agent", *std::exchange(agentForPage_, {}));
	if (uint64_t(args["revision"].getWithDefault<int64_t>(0)) != revision_) {
		out.addMember("source", draft_);
		out.addMember("interface", describeInterface());
	}
	if (uint64_t(args["generation"].getWithDefault<int64_t>(0)) != generation_)
		out.addMember("controls", choc::value::createArray(count, [&](uint32_t i) {
			              const auto &c = latest_->controls[i];
			              return choc::value::createObject({}, "id", int64_t(c.id), "name", c.name, "group", c.group, "min", c.min, "max",
			                                               c.max, "def", c.def, "stepped", c.stepped, "slot", int32_t(c.slot));
		              }));
	return out;
}

// ---- audio thread -----------------------------------------------------------------------------------------------

Plugin::EventList::EventList() : storage((256 * 1024) / sizeof(std::max_align_t)) {
	offsets.reserve(4096);
	list = {.ctx = this,
	        .size = [](const clap_input_events *l) { return uint32_t(static_cast<EventList *>(l->ctx)->offsets.size()); },
	        .get = [](const clap_input_events *l, uint32_t i) -> const clap_event_header * {
		        auto *self = static_cast<EventList *>(l->ctx);
		        return i < self->offsets.size() ? reinterpret_cast<const clap_event_header *>(&self->storage[self->offsets[i]]) : nullptr;
	        }};
}

void Plugin::EventList::add(const clap_event_header *e) {
	const size_t units = (e->size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t);
	if (used + units > storage.size() || offsets.size() == offsets.capacity()) return;
	std::memcpy(&storage[used], e, e->size);
	offsets.push_back(uint32_t(used));
	used += units;
}

bool Plugin::startProcessing() {
	fadeIn_ = true;
	if (playing_) playing_->inner->startProcessing();
	return true;
}

void Plugin::stopProcessing() {
	if (playing_) playing_->inner->stopProcessing();
	held_.clear();
	sent_.clear();
	preview_.reset();
}

void Plugin::reset() {
	held_.clear();
	sent_.clear();
	preview_.reset();
	if (playing_) playing_->inner->plugin()->reset(playing_->inner->plugin());
}

void Plugin::takePending() {
	auto *next = pending_.exchange(nullptr, std::memory_order_acquire);
	if (!next) return;
	// nobody else would end the notes the old patch started
	const auto sounding = sent_;
	sounding.each([&](int channel, int key, float) {
		const auto off = noteEvent(channel, key, 0);
		sendNote(&off.header);
	});
	preview_.reset();
	if (playing_) {
		playing_->inner->stopProcessing();
		retired_.store(playing_, std::memory_order_release); // empty: checked by process()
		host_->request_callback(host_);
	}
	playing_ = next;
	playing_->inner->startProcessing();
	fadeIn_ = true;
	// keys still down play on in the new patch
	held_.each([&](int channel, int key, float velocity) {
		const auto on = noteEvent(channel, key, velocity);
		if (app_ && playing_->kind == Kind::Effect) preview_.add(&on.header);
		else events_.add(&on.header);
	});
}

// A note from a MIDI effect: to the DAW, in the app to the test sound.
void Plugin::sendNote(const clap_event_header *h) {
	union {
		clap_event_header header;
		clap_event_note note;
		clap_event_note_expression expression;
		clap_event_midi midi;
	} e;
	if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->size > sizeof(e)) return;
	std::memcpy(&e, h, h->size);
	// the patch may have a port for each channel, we have one
	if (h->type == CLAP_EVENT_MIDI) e.midi.port_index = 0;
	else if (h->type == CLAP_EVENT_NOTE_EXPRESSION) e.expression.port_index = 0;
	else if (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF || h->type == CLAP_EVENT_NOTE_CHOKE) e.note.port_index = 0;
	else return;

	if (const auto n = noteOf(h)) {
		sent_.apply(*n);
		if (recording_ && recording_->noteCount < recording_->notes.size())
			recording_->notes[recording_->noteCount++] = {recording_->used + h->time, n->key, n->velocity};
	}
	if (app_) preview_.add(&e.header);
	else if (home_ == Kind::Midi && out_) out_->try_push(out_, &e.header);
}

void Plugin::toHost(uint16_t type, uint32_t slot, double value, uint32_t time) {
	if (!out_) return;
	if (type == CLAP_EVENT_PARAM_VALUE) {
		clap_event_param_value e{};
		e.header = {sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, type, 0};
		e.param_id = slot;
		e.note_id = e.port_index = e.channel = e.key = -1;
		e.value = value;
		out_->try_push(out_, &e.header);
	} else {
		clap_event_param_gesture e{};
		e.header = {sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, type, 0};
		e.param_id = slot;
		out_->try_push(out_, &e.header);
	}
}

// The patch changed one of its own controls (MIDI learn in the code), sent a note, or a voice ended.
void Plugin::innerEvent(const clap_event_header *h) {
	if (!out_ || h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
	if (h->type == CLAP_EVENT_NOTE_END) {
		if (home_ == Kind::Synth) out_->try_push(out_, h);
	} else if (playing_ && playing_->kind == Kind::Midi && h->type != CLAP_EVENT_PARAM_VALUE) {
		sendNote(h);
	} else if (h->type == CLAP_EVENT_PARAM_VALUE && playing_) {
		auto *e = reinterpret_cast<const clap_event_param_value *>(h);
		const int i = playing_->find(e->param_id);
		if (i < 0) return;
		const auto &c = playing_->controls[size_t(i)];
		playing_->values[size_t(i)].store(e->value, std::memory_order_relaxed);
		if (c.slot < 0) return;
		slotValues_[size_t(c.slot)].store(c.toNormalized(e->value), std::memory_order_relaxed);
		toHost(CLAP_EVENT_PARAM_VALUE, uint32_t(c.slot), c.toNormalized(e->value), h->time);
	}
}

// The block's events for the patch: the page's, then the DAW's with its parameters turned into the patch's.
void Plugin::collect(const clap_input_events *in, const clap_output_events *out, bool notes) {
	out_ = out;
	auto setControl = [&](int index, double value, const clap_event_param_value &like) {
		auto e = like;
		e.param_id = playing_->controls[size_t(index)].id;
		e.cookie = nullptr;
		e.value = value;
		playing_->values[size_t(index)].store(value, std::memory_order_relaxed);
		events_.add(&e.header);
	};

	auto addNote = [&](const clap_event_header *h, const NoteChange &n) {
		held_.apply(n);
		if (app_ && playing_ && playing_->kind == Kind::Effect) preview_.add(h);
		else events_.add(h);
	};

	for (UiEvent u; uiEvents_.pop(u);) {
		if (!playing_ || u.generation != playing_->generation || u.index >= playing_->controls.size()) continue;
		const auto &c = playing_->controls[u.index];
		if (c.slot >= 0 && u.kind == UiEvent::Begin) toHost(CLAP_EVENT_PARAM_GESTURE_BEGIN, uint32_t(c.slot), 0, 0);
		clap_event_param_value e{};
		e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
		e.note_id = e.port_index = e.channel = e.key = -1;
		const double value = std::clamp(c.stepped ? std::round(u.value) : u.value, c.min, c.max);
		setControl(int(u.index), value, e);
		if (c.slot < 0) continue;
		slotValues_[size_t(c.slot)].store(c.toNormalized(value), std::memory_order_relaxed);
		toHost(CLAP_EVENT_PARAM_VALUE, uint32_t(c.slot), c.toNormalized(value), 0);
		if (u.kind == UiEvent::End) toHost(CLAP_EVENT_PARAM_GESTURE_END, uint32_t(c.slot), 0, 0);
	}
	if (notes)
		for (UiEvent u; uiNotes_.pop(u);) {
			const auto n = noteEvent(0, int(u.index), u.kind == UiEvent::NoteOn ? std::max(float(u.value), 1.0f / 127) : 0);
			addNote(&n.header, *noteOf(&n.header));
		}

	for (uint32_t i = 0, n = in ? in->size(in) : 0; i < n; ++i) {
		const auto *h = in->get(in, i);
		if (!h) continue;
		const bool core = h->space_id == CLAP_CORE_EVENT_SPACE_ID;
		if (core && h->type == CLAP_EVENT_PARAM_VALUE) {
			auto *e = reinterpret_cast<const clap_event_param_value *>(h);
			if (e->param_id >= kNumSlots) continue;
			slotValues_[e->param_id].store(std::clamp(e->value, 0.0, 1.0), std::memory_order_relaxed);
			if (const int index = playing_ ? playing_->slots[e->param_id] : -1; index >= 0)
				setControl(index, playing_->controls[size_t(index)].toInner(e->value), *e);
		} else if (core && (h->type == CLAP_EVENT_PARAM_MOD || h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ||
		                    h->type == CLAP_EVENT_PARAM_GESTURE_END)) {
			continue; // our parameters aren't modulatable
		} else if (const auto n = noteOf(h); n && notes) {
			addNote(h, *n);
		} else {
			events_.add(h);
		}
	}
}

void Plugin::flush(const clap_input_events *in, const clap_output_events *out) {
	events_.clear();
	collect(in, out, false);
	if (playing_) playing_->inner->paramsFlush(&events_.list, &innerOut_);
	out_ = nullptr;
}

void Plugin::record(const clap_audio_buffer *out, uint32_t frames) {
	if (!recording_) return;
	auto &r = *recording_;
	r.audio = out != nullptr;
	const auto n = std::min<size_t>(frames, r.samples.size() - r.used);
	if (out) {
		const float scale = out->channel_count ? 1.0f / float(out->channel_count) : 0;
		for (size_t i = 0; i < n; ++i) {
			float sum = 0;
			for (uint32_t c = 0; c < out->channel_count; ++c) sum += out->data32[c][i];
			r.samples[r.used + i] = sum * scale;
		}
	}
	r.used += n;
	if (r.used == r.samples.size()) listenOut_.store(std::exchange(recording_, nullptr), std::memory_order_release);
}

void Plugin::show(const clap_audio_buffer *out, uint32_t frames) {
	if (!out || !out->channel_count) return;
	const float scale = 1.0f / float(out->channel_count);
	const auto at = scopeAt_.load(std::memory_order_relaxed);
	for (uint32_t i = 0; i < frames; ++i) {
		float sum = 0;
		for (uint32_t c = 0; c < out->channel_count; ++c) sum += out->data32[c][i];
		scope_[(at + i) % scope_.size()].store(sum * scale, std::memory_order_relaxed);
	}
	scopeAt_.store(at + frames, std::memory_order_release);
}

// The app has no song: 120 BPM, always running, so patches in time with one can be tried.
const clap_event_transport *Plugin::appTransport(uint32_t frames) {
	constexpr double kTempo = 120;
	transport_.header = {sizeof(transport_), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
	transport_.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
	                   CLAP_TRANSPORT_HAS_TIME_SIGNATURE | CLAP_TRANSPORT_IS_PLAYING;
	transport_.song_pos_beats = clap_beattime(std::llround(beats_ * double(CLAP_BEATTIME_FACTOR)));
	transport_.song_pos_seconds = clap_sectime(std::llround(beats_ * 60 / kTempo * double(CLAP_SECTIME_FACTOR)));
	transport_.tempo = kTempo;
	transport_.bar_number = int32_t(beats_ / 4);
	transport_.bar_start = clap_beattime(transport_.bar_number) * 4 * CLAP_BEATTIME_FACTOR;
	transport_.tsig_num = transport_.tsig_denom = 4;
	beats_ += double(frames) / sampleRate_ * kTempo / 60;
	return &transport_;
}

clap_process_status Plugin::process(const clap_process *p) {
	const uint32_t frames = p->frames_count;
	const auto *out = p->audio_outputs_count ? &p->audio_outputs[0] : nullptr; // none: a MIDI effect in a DAW
	float *const *outData = out ? out->data32 : nullptr;
	const uint32_t outChannels = out ? out->channel_count : 0;
	const bool hasInput = home_ == Kind::Effect && p->audio_inputs_count > 0;
	const float *const *in = hasInput ? p->audio_inputs[0].data32 : nullptr;
	uint32_t inChannels = hasInput ? p->audio_inputs[0].channel_count : 0;
	const auto *transport = app_ && !p->transport ? appTransport(frames) : p->transport;
	songPlays_.store(transport && (transport->flags & CLAP_TRANSPORT_IS_PLAYING), std::memory_order_relaxed);
	songTempo_.store(transport && (transport->flags & CLAP_TRANSPORT_HAS_TEMPO) ? transport->tempo : 0, std::memory_order_relaxed);
	out_ = p->out_events;
	if (!recording_) recording_ = listenIn_.exchange(nullptr, std::memory_order_acquire);

	// a waiting patch: this block fades the old one out, the next starts the new one
	events_.clear();
	bool fadeOut = false;
	if (pending_.load(std::memory_order_relaxed) && !retired_.load(std::memory_order_acquire)) {
		if (playing_ && !swapNext_) {
			fadeOut = swapNext_ = true;
		} else {
			swapNext_ = false;
			takePending();
		}
	}
	collect(p->in_events, p->out_events, true);

	float *const previewIn[] = {previewBuffer_.data(), previewBuffer_.data()};
	if (app_ && playing_ && playing_->kind == Kind::Effect) {
		preview_.render(previewBuffer_.data(), frames);
		in = previewIn;
		inChannels = 2;
	}
	if (playing_) {
		playing_->inner->process(in, inChannels, outData, outChannels, frames, p->steady_time, transport, &events_.list, &innerOut_);
	} else {
		for (uint32_t c = 0; c < outChannels; ++c) {
			if (c < inChannels) {
				if (in[c] != outData[c]) std::memcpy(outData[c], in[c], sizeof(float) * frames);
			} else {
				std::memset(outData[c], 0, sizeof(float) * frames);
			}
		}
		if (home_ == Kind::Midi) // notes pass through, as audio does
			for (uint32_t i = 0, n = events_.list.size(&events_.list); i < n; ++i) sendNote(events_.list.get(&events_.list, i));
	}
	if (app_ && playing_ && playing_->kind == Kind::Midi && outChannels > 0) {
		preview_.render(outData[0], frames);
		for (uint32_t c = 1; c < outChannels; ++c) std::memcpy(outData[c], outData[0], sizeof(float) * frames);
	}
	if (silentOutput_)
		for (uint32_t c = 0; c < outChannels; ++c) std::memset(outData[c], 0, sizeof(float) * frames);
	out_ = nullptr;

	const float step = frames ? 1.0f / float(frames) : 0;
	for (uint32_t c = 0; c < outChannels; ++c) {
		float *x = outData[c], peak = 0;
		for (uint32_t i = 0; i < frames; ++i) {
			float y = std::isfinite(x[i]) ? std::clamp(x[i], -kCeiling, kCeiling) : 0.0f;
			if (fadeOut) y *= 1 - float(i + 1) * step;
			else if (fadeIn_) y *= float(i + 1) * step;
			x[i] = y;
			peak = std::max(peak, std::abs(y));
		}
		if (c < 2 && peak > peak_[c].load(std::memory_order_relaxed)) peak_[c].store(peak, std::memory_order_relaxed);
	}
	if (!fadeOut) fadeIn_ = false;
	record(out, frames);
	show(out, frames);
	return CLAP_PROCESS_CONTINUE;
}

// ---- CLAP -------------------------------------------------------------------------------------------------------

struct Plugin::Glue {
	static Plugin &of(const clap_plugin *p) { return *static_cast<Plugin *>(p->plugin_data); }

	static constexpr clap_plugin_audio_ports audioPorts = {
		.count = [](const clap_plugin *p, bool isInput) -> uint32_t { return of(p).hasAudioPort(isInput) ? 1 : 0; },
		.get = [](const clap_plugin *p, uint32_t index, bool isInput, clap_audio_port_info *info) {
			if (index != 0 || !of(p).hasAudioPort(isInput)) return false;
			*info = {};
			info->id = isInput ? 1 : 0;
			std::snprintf(info->name, sizeof(info->name), "%s", isInput ? "Input" : "Output");
			info->flags = CLAP_AUDIO_PORT_IS_MAIN;
			info->channel_count = 2;
			info->port_type = CLAP_PORT_STEREO;
			info->in_place_pair = of(p).home_ != Kind::Effect ? CLAP_INVALID_ID : isInput ? 0 : 1;
			return true;
		},
	};
	static constexpr clap_plugin_note_ports notePorts = {
		.count = [](const clap_plugin *p, bool isInput) -> uint32_t { return of(p).hasNotePort(isInput) ? 1 : 0; },
		.get = [](const clap_plugin *p, uint32_t index, bool isInput, clap_note_port_info *info) {
			if (index != 0 || !of(p).hasNotePort(isInput)) return false;
			*info = {};
			info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
			info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
			std::snprintf(info->name, sizeof(info->name), "%s", isInput ? "Notes" : "Notes out");
			info->id = 0; // clap-wrapper's AU looks for a note's port index among the ids
			return true;
		},
	};
	static constexpr clap_plugin_params params = {
		.count = [](const clap_plugin *) -> uint32_t { return kNumSlots; },
		.get_info = [](const clap_plugin *p, uint32_t index, clap_param_info *info) { return of(p).paramInfo(index, info); },
		.get_value = [](const clap_plugin *p, clap_id id, double *value) {
			if (id >= kNumSlots) return false;
			*value = of(p).paramValue(id);
			return true;
		},
		.value_to_text = [](const clap_plugin *p, clap_id id, double value, char *out, uint32_t size) {
			return id < kNumSlots && of(p).paramText(id, value, out, size);
		},
		.text_to_value = [](const clap_plugin *p, clap_id id, const char *text, double *value) {
			return id < kNumSlots && of(p).paramFromText(id, text, value);
		},
		.flush = [](const clap_plugin *p, const clap_input_events *in, const clap_output_events *out) { of(p).flush(in, out); },
	};
	static constexpr clap_plugin_state state = {
		.save = [](const clap_plugin *p, const clap_ostream *s) { return of(p).save(s); },
		.load = [](const clap_plugin *p, const clap_istream *s) { return of(p).load(s); },
	};
	static constexpr clap_plugin_tail tail = {
		.get = [](const clap_plugin *p) -> uint32_t { return of(p).tail_.load(std::memory_order_relaxed); },
	};
	static constexpr clap_plugin_gui gui = {
		.is_api_supported = [](const clap_plugin *, const char *api, bool floating) { return !floating && !std::strcmp(api, Editor::windowApi()); },
		.get_preferred_api = [](const clap_plugin *, const char **api, bool *floating) {
			*api = Editor::windowApi();
			*floating = false;
			return true;
		},
		.create = [](const clap_plugin *p, const char *api, bool floating) {
			if (floating || std::strcmp(api, Editor::windowApi()) != 0) return false;
			of(p).editor_ = Editor::create(of(p));
			if (of(p).editor_) of(p).agent_ = std::make_unique<AgentServer>();
#if defined(__linux__)
			const auto *timers = static_cast<const clap_host_timer_support *>(of(p).host_->get_extension(of(p).host_, CLAP_EXT_TIMER_SUPPORT));
			if (of(p).editor_ && (!timers || !timers->register_timer(of(p).host_, 16, &of(p).pumpTimer_))) {
				of(p).agent_.reset();
				of(p).editor_.reset(); // nothing would ever draw it
			}
#endif
			return of(p).editor_ != nullptr;
		},
		.destroy = [](const clap_plugin *p) {
#if defined(__linux__)
			if (of(p).editor_)
				if (const auto *timers = static_cast<const clap_host_timer_support *>(of(p).host_->get_extension(of(p).host_, CLAP_EXT_TIMER_SUPPORT)))
					timers->unregister_timer(of(p).host_, of(p).pumpTimer_);
#endif
			of(p).agent_.reset();
			of(p).agentForPage_.reset();
			of(p).upload_.reset();
			of(p).published_.reset();
			of(p).editor_.reset();
		},
		.set_scale = [](const clap_plugin *p, double scale) {
			if (of(p).editor_) of(p).editor_->setScale(scale);
			return of(p).editor_ != nullptr;
		},
		.get_size = [](const clap_plugin *p, uint32_t *w, uint32_t *h) {
			if (!of(p).editor_) return false;
			*w = of(p).editor_->width;
			*h = of(p).editor_->height;
			return true;
		},
		.can_resize = [](const clap_plugin *) { return true; },
		.get_resize_hints = [](const clap_plugin *, clap_gui_resize_hints *hints) {
			*hints = {.can_resize_horizontally = true, .can_resize_vertically = true};
			return true;
		},
		.adjust_size = [](const clap_plugin *p, uint32_t *w, uint32_t *h) {
			const double scale = of(p).editor_ ? of(p).editor_->scale() : 1;
			*w = std::max(*w, uint32_t(std::lround(Editor::kMinWidth * scale)));
			*h = std::max(*h, uint32_t(std::lround(Editor::kMinHeight * scale)));
			return true;
		},
		.set_size = [](const clap_plugin *p, uint32_t w, uint32_t h) {
			if (!of(p).editor_) return false;
			of(p).editor_->setSize(w, h);
			return true;
		},
		.set_parent = [](const clap_plugin *p, const clap_window *window) { return of(p).editor_ && of(p).editor_->setParent(window); },
		.set_transient = [](const clap_plugin *, const clap_window *) { return false; },
		.suggest_title = [](const clap_plugin *, const char *) {},
		.show = [](const clap_plugin *p) {
			if (of(p).editor_) of(p).editor_->setVisible(true);
			return of(p).editor_ != nullptr;
		},
		.hide = [](const clap_plugin *p) {
			if (of(p).editor_) of(p).editor_->setVisible(false);
			return of(p).editor_ != nullptr;
		},
	};

	static constexpr clap_plugin_timer_support timer = {
		.on_timer = [](const clap_plugin *p, clap_id) {
			if (of(p).editor_) of(p).editor_->pump();
		},
	};

	static const void *extension(const clap_plugin *, const char *id) {
#if defined(__linux__)
		if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &timer;
#endif
		if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &audioPorts;
		if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &notePorts;
		if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &params;
		if (!std::strcmp(id, CLAP_EXT_STATE)) return &state;
		if (!std::strcmp(id, CLAP_EXT_TAIL)) return &tail;
		if (!std::strcmp(id, CLAP_EXT_GUI)) return &gui;
		return nullptr;
	}

	static constexpr clap_plugin vtable = {
		.desc = nullptr,
		.plugin_data = nullptr,
		.init = [](const clap_plugin *p) { return of(p).init(); },
		.destroy = [](const clap_plugin *p) { delete &of(p); },
		.activate = [](const clap_plugin *p, double rate, uint32_t min, uint32_t max) { return of(p).activate(rate, min, max); },
		.deactivate = [](const clap_plugin *p) { of(p).deactivate(); },
		.start_processing = [](const clap_plugin *p) { return of(p).startProcessing(); },
		.stop_processing = [](const clap_plugin *p) { of(p).stopProcessing(); },
		.reset = [](const clap_plugin *p) { of(p).reset(); },
		.process = [](const clap_plugin *p, const clap_process *process) { return of(p).process(process); },
		.get_extension = extension,
		.on_main_thread = [](const clap_plugin *p) { of(p).housekeeping(); },
	};
};

const clap_plugin &Plugin::vtable() { return Glue::vtable; }

} // namespace breadboard
