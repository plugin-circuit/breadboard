#include "State.h"

#include <algorithm>
#include <choc/text/choc_JSON.h>

#include <cstring>

namespace breadboard {

namespace {

// "BRDB", version, then three length-prefixed blobs: JSON, module, inner state. Little endian (every platform we ship).
constexpr uint32_t kMagic = 0x42445242, kVersion = 1;
constexpr uint32_t kMaxBlob = 256u << 20; // a corrupt length must not make us allocate gigabytes

bool writeAll(const clap_ostream *s, const void *data, uint64_t size) {
	auto *p = static_cast<const uint8_t *>(data);
	while (size > 0) {
		const int64_t n = s->write(s, p, size);
		if (n <= 0) return false;
		p += n;
		size -= uint64_t(n);
	}
	return true;
}
bool readAll(const clap_istream *s, void *data, uint64_t size) {
	auto *p = static_cast<uint8_t *>(data);
	while (size > 0) {
		const int64_t n = s->read(s, p, size);
		if (n <= 0) return false;
		p += n;
		size -= uint64_t(n);
	}
	return true;
}
bool writeBlob(const clap_ostream *s, const void *data, size_t size) {
	const auto n = uint32_t(size);
	return size <= kMaxBlob && writeAll(s, &n, sizeof(n)) && writeAll(s, data, n);
}
template <typename Blob> bool readBlob(const clap_istream *s, Blob &out) {
	uint32_t left = 0;
	if (!readAll(s, &left, sizeof(left)) || left > kMaxBlob) return false;
	// grows as data really arrives
	while (left > 0) {
		const uint32_t n = std::min<uint32_t>(left, 1u << 20);
		const size_t at = out.size();
		out.resize(at + n);
		if (!readAll(s, out.data() + at, n)) return false;
		left -= n;
	}
	return true;
}

} // namespace

bool writeState(const SavedState &state, const clap_ostream *stream) {
	auto json = choc::value::createObject({});
	json.addMember("draft", state.draft);
	json.addMember("source", state.source);
	json.addMember("name", state.name);
	json.addMember("ui", state.ui);
	json.addMember("view", state.view);
	json.addMember("visual", state.visual);
	json.addMember("shape", state.shape);
	json.addMember("slots", choc::value::createArray(kNumSlots, [&](uint32_t i) { return state.slots[i]; }));
	json.addMember("values", choc::value::createArray(kNumSlots, [&](uint32_t i) { return state.values[i]; }));
	const auto text = choc::json::toString(json);
	const uint32_t head[] = {kMagic, kVersion};
	return writeAll(stream, head, sizeof(head)) && writeBlob(stream, text.data(), text.size()) &&
	       writeBlob(stream, state.module.data(), state.module.size()) &&
	       writeBlob(stream, state.inner.data(), state.inner.size());
}

std::optional<SavedState> readState(const clap_istream *stream) {
	uint32_t head[2] = {};
	std::string text;
	SavedState state;
	if (!readAll(stream, head, sizeof(head)) || head[0] != kMagic || head[1] != kVersion) return {};
	if (!readBlob(stream, text) || !readBlob(stream, state.module) || !readBlob(stream, state.inner)) return {};
	try {
		const auto json = choc::json::parse(text);
		state.draft = json["draft"].getWithDefault<std::string>("");
		state.source = json["source"].getWithDefault<std::string>("");
		state.name = json["name"].getWithDefault<std::string>("");
		auto optional = [&](const char *name, std::string &out) { // newer than the first projects
			if (json.hasObjectMember(name)) out = json[name].getWithDefault<std::string>(out);
		};
		optional("ui", state.ui);
		optional("view", state.view);
		optional("visual", state.visual);
		optional("shape", state.shape);
		const auto slots = json["slots"], values = json["values"];
		for (uint32_t i = 0; i < kNumSlots; ++i) {
			if (slots.isArray() && i < slots.size()) state.slots[i] = slots[i].getWithDefault<int64_t>(kNoControl);
			if (values.isArray() && i < values.size())
				state.values[i] = std::clamp(values[i].getWithDefault<double>(0), 0.0, 1.0);
		}
	} catch (const std::exception &) {
		return {};
	}
	return state;
}

} // namespace breadboard
