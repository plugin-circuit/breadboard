#include "Workbench.h"

#include "Platform.h"
#include "core/Util.h"

#include <choc/memory/choc_Base64.h>
#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace breadboard {

using choc::value::Value;
using choc::value::ValueView;
using plugincircuit::Paths;

Workbench::~Workbench() {
	delete listenIn_.exchange(nullptr);
	delete listenOut_.exchange(nullptr);
	delete recording_;
}

void Workbench::open(PageWindow *window) {
	window_ = window;
	if (!agent_) agent_ = std::make_unique<AgentServer>();
}

void Workbench::close() {
	if (listening_)
		for (const auto key : listening_->keys) instance_.play(key, false);
	listening_.reset();
	agent_.reset();
	agentForPage_.reset();
	upload_.reset();
	published_.reset();
	window_ = nullptr;
}

// ---- the page ---------------------------------------------------------------------------------------------------

bool Workbench::request(const std::string &command, const ValueView &args) {
	if (command == "export" || command == "upload") {
		if (const auto why = publish(command, args); !why.empty()) published_ = choc::value::createObject({}, "error", why);
	} else if (command == "openPublished") {
		if (window_ && !publishedUrl_.empty()) window_->openInBrowser(publishedUrl_);
	} else if (command == "screenshot") {
		takeScreenshot(args);
	} else if (command == "agentReply") {
		if (!agent_) return true;
		auto answer = instance_.describe();
		for (uint32_t i = 0; i < args.size(); ++i) {
			const auto member = args.getObjectMemberAt(i);
			answer.setMember(member.name, member.value);
		}
		agent_->reply(answer);
	} else {
		return false;
	}
	return true;
}

void Workbench::addTo(Value &poll) {
	finishUpload();
	if (published_) poll.addMember("published", *std::exchange(published_, {}));
	if (agentForPage_) poll.addMember("agent", *std::exchange(agentForPage_, {}));
}

// ---- export and upload ------------------------------------------------------------------------------------------

// who publishes, kept for the next time
static std::filesystem::path publisherFile() { return Paths::root() / "breadboard" / "publisher.json"; }

Value Workbench::publisher() {
	try {
		std::ifstream in(publisherFile());
		if (in) return choc::json::parse(std::string(std::istreambuf_iterator<char>(in), {}));
	} catch (const std::exception &) {
	}
	return choc::value::createObject({});
}

std::string Workbench::publish(const std::string &command, const ValueView &args) {
	auto text = [&](const char *name) { return args[name].getWithDefault<std::string>(""); };
	std::vector<uint8_t> bundle;
	if (!choc::base64::decodeToContainer(bundle, text("bundle")) || bundle.empty()) return "The plugin didn't arrive whole";
	if (!window_) return "The window is closed";

	std::error_code ec;
	std::filesystem::create_directories(publisherFile().parent_path(), ec);
	std::ofstream(publisherFile()) << choc::json::toString(choc::value::createObject({}, "author", text("author"), "user", text("user")));

	if (command == "export") {
		window_->saveFile(text("fileName"), std::move(bundle), [this](const std::string &error, const std::string &path) {
			published_ = choc::value::createObject({}, "error", error, "path", path);
		});
	} else {
		if (upload_) return "An upload is still running";
		upload_ = Upload::start({Paths::apiBase(), text("user"), text("meta"), std::move(bundle)});
	}
	return {};
}

void Workbench::finishUpload() {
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
	if (error.empty()) publishedUrl_ = Paths::apiBase() + "/plugins/" + plugincircuit::urlEncode(id);
	published_ = choc::value::createObject({}, "error", error, "url", error.empty() ? publishedUrl_ : std::string());
}

// ---- AI agents --------------------------------------------------------------------------------------------------

void Workbench::fail(const std::string &why) { agent_->reply(choc::value::createObject({}, "error", why)); }

void Workbench::serveAgent() {
	if (!agent_) return;
	finishListening();
	const auto request = agent_->take();
	if (!request || !request->isObject()) return;
	const auto command = (*request)["command"].getWithDefault<std::string>("");
	if (command == "describe") {
		agent_->reply(instance_.describe());
	} else if (command == "get" || command == "set" || command == "context" || command == "getUi" || command == "setUi" || command == "screenshot") {
		if (const auto why = instance_.pageAway(); !why.empty()) fail(why);
		else agentForPage_ = *request;
	} else if (command == "control") {
		std::optional<double> value;
		if (request->hasObjectMember("value")) value = (*request)["value"].getWithDefault<double>(0);
		const auto why = instance_.turn((*request)["name"].getWithDefault<std::string>(""), value);
		if (why.empty()) agent_->reply(choc::value::createObject({}, "ok", true));
		else fail(why);
	} else if (command == "listen") {
		if (const auto why = startListening(*request); !why.empty()) fail(why);
	} else {
		fail("Unknown command");
	}
}

void Workbench::takeScreenshot(const ValueView &area) {
	if (!window_ || !agent_) return;
	auto number = [&](const char *name) { return area[name].getWithDefault<double>(0); };
	// not called once the window is gone, and the server lives as long as the window
	window_->snapshot(number("x"), number("y"), number("width"), number("height"), [this](std::vector<uint8_t> png) {
		if (!agent_) return;
		if (png.empty()) fail("The window couldn't be captured");
		else agent_->reply(choc::value::createObject({}, "png", choc::base64::encodeToString(png.data(), png.size())));
	});
}

std::string Workbench::startListening(const ValueView &args) {
	if (!runs_) return "The host isn't running audio";
	if (recorderBusy_) return "A recording is still running";
	const double seconds = std::clamp(args["seconds"].getWithDefault<double>(1), 0.2, 10.0);
	auto recording = std::make_unique<Recording>();
	recording->samples.resize(size_t(seconds * sampleRate_));
	const auto now = std::chrono::steady_clock::now();
	const auto after = [&](double s) { return now + std::chrono::milliseconds(int(s * 1000)); };
	listening_ = Listening{after(seconds * 0.7), after(seconds + 3), {}};
	if (const auto notes = args["notes"]; instance_.takesNotes() && notes.isArray())
		for (uint32_t i = 0; i < std::min(notes.size(), 16u); ++i)
			if (const auto key = notes[i].getWithDefault<int64_t>(-1); key >= 0 && key < 128) {
				listening_->keys.push_back(uint32_t(key));
				instance_.play(uint32_t(key), true);
			}
	recorderBusy_ = true;
	listenIn_.store(recording.release(), std::memory_order_release);
	host_->request_process(host_);
	return {};
}

void Workbench::finishListening() {
	const std::unique_ptr<Recording> done(listenOut_.exchange(nullptr, std::memory_order_acquire));
	if (done) recorderBusy_ = false;
	if (!listening_) return;
	const auto now = std::chrono::steady_clock::now();
	const bool over = done || now >= listening_->giveUp;
	if (over || now >= listening_->release)
		for (const auto key : std::exchange(listening_->keys, {})) instance_.play(key, false);
	if (!over) return;
	listening_.reset();
	if (done) return agent_->reply(analyse(*done, sampleRate_));
	if (auto *back = listenIn_.exchange(nullptr)) { // never picked up; else it comes back through listenOut_
		delete back;
		recorderBusy_ = false;
	}
	fail("The host isn't playing audio through this plugin");
}

// ---- audio thread -----------------------------------------------------------------------------------------------

void Workbench::sent(int key, float velocity, uint32_t time) {
	if (recording_ && recording_->noteCount < recording_->notes.size())
		recording_->notes[recording_->noteCount++] = {recording_->used + time, key, velocity};
}

void Workbench::endBlock(const float *const *out, uint32_t channels, uint32_t frames) {
	if (!recording_) return;
	auto &r = *recording_;
	r.audio = out != nullptr;
	const auto n = std::min<size_t>(frames, r.samples.size() - r.used);
	if (out && channels) {
		const float scale = 1.0f / float(channels);
		for (size_t i = 0; i < n; ++i) {
			float sum = 0;
			for (uint32_t c = 0; c < channels; ++c) sum += out[c][i];
			r.samples[r.used + i] = sum * scale;
		}
	}
	r.used += n;
	if (r.used == r.samples.size()) listenOut_.store(std::exchange(recording_, nullptr), std::memory_order_release);
}

} // namespace breadboard
