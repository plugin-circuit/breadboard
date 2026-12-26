// The AUs as Logic runs them, straight from the bundle: nothing is installed, no audio device is opened. No patch is loaded,
// so notes and sound pass through.
// breadboard-au-test <Breadboard.component> <its binary> <the synth's place in the list> <the effect's> <the MIDI effect's>
// Plugin Circuit runs it on its own, too.
#include <AudioToolbox/AudioToolbox.h>

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(ok, ...)                                                                                                 \
	do {                                                                                                               \
		if (!(ok)) {                                                                                                   \
			std::fprintf(stderr, "FAILED %s:%d: %s  ", __FILE__, __LINE__, #ok);                                       \
			std::fprintf(stderr, "" __VA_ARGS__);                                                                      \
			std::fprintf(stderr, "\n");                                                                                \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (0)

static constexpr UInt32 kFrames = 256;
static std::vector<std::vector<UInt8>> sent;

// The bundle must name the plugin, or no DAW finds it
static void checkListed(const char *bundle, int index, OSType type) {
	auto url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(bundle), CFIndex(std::string(bundle).size()), true);
	auto info = CFBundleCopyInfoDictionaryForURL(url);
	auto list = info ? static_cast<CFArrayRef>(CFDictionaryGetValue(info, CFSTR("AudioComponents"))) : nullptr;
	CHECK(list && index < CFArrayGetCount(list), "no plugin %d in Info.plist", index);
	auto entry = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, index));
	const auto text = [&](CFStringRef key) {
		char buffer[256] = "";
		auto value = static_cast<CFStringRef>(CFDictionaryGetValue(entry, key));
		CHECK(value && CFStringGetCString(value, buffer, sizeof(buffer), kCFStringEncodingUTF8));
		return std::string(buffer);
	};
	const char code[] = {char(type >> 24), char(type >> 16), char(type >> 8), char(type), 0};
	CHECK(text(CFSTR("type")) == code && text(CFSTR("factoryFunction")) == "wrapAsAUV2_inst" + std::to_string(index) + "Factory");
	CFRelease(info);
	CFRelease(url);
}

static AudioUnit open(void *library, int index, OSType type, OSType subtype) {
	const auto name = "wrapAsAUV2_inst" + std::to_string(index) + "Factory";
	auto factory = reinterpret_cast<AudioComponentFactoryFunction>(dlsym(library, name.c_str()));
	CHECK(factory, "%s", name.c_str());
	const AudioComponentDescription description{type, subtype, 'Test', 0, 0}; // not the installed one
	AudioUnit unit = nullptr;
	auto component = AudioComponentRegister(&description, CFSTR("Test: Breadboard"), 1, factory);
	CHECK(component && AudioComponentInstanceNew(component, &unit) == noErr);
	return unit;
}

static float render(AudioUnit unit, double at) {
	float samples[2][kFrames];
	for (auto &channel : samples)
		for (float &s : channel) s = 9; // must be written
	struct {
		AudioBufferList list;
		AudioBuffer second;
	} buffers{};
	buffers.list.mNumberBuffers = 2;
	for (int c = 0; c < 2; ++c) buffers.list.mBuffers[c] = {1, sizeof(samples[c]), samples[c]};
	AudioTimeStamp time{};
	time.mFlags = kAudioTimeStampSampleTimeValid;
	time.mSampleTime = at;
	AudioUnitRenderActionFlags flags = 0;
	const OSStatus status = AudioUnitRender(unit, &flags, &time, 0, kFrames, &buffers.list);
	CHECK(status == noErr, "render: %d", int(status));
	float peak = 0;
	for (int c = 0; c < 2; ++c)
		for (UInt32 i = 0; i < kFrames; ++i) peak = std::max(peak, std::abs(static_cast<float *>(buffers.list.mBuffers[c].mData)[i]));
	return peak;
}

int main(int argc, char **argv) {
	CHECK(argc == 6);
	checkListed(argv[1], std::atoi(argv[3]), kAudioUnitType_MusicDevice);
	checkListed(argv[1], std::atoi(argv[4]), kAudioUnitType_Effect);
	checkListed(argv[1], std::atoi(argv[5]), kAudioUnitType_MIDIProcessor);
	void *library = dlopen((std::string(argv[1]) + "/Contents/MacOS/" + argv[2]).c_str(), RTLD_NOW);
	CHECK(library, "%s", dlerror());

	auto synth = open(library, std::atoi(argv[3]), kAudioUnitType_MusicDevice, 'BbSy');
	CHECK(AudioUnitInitialize(synth) == noErr);
	CHECK(render(synth, 0) == 0, "silent without a patch");

	auto effect = open(library, std::atoi(argv[4]), kAudioUnitType_Effect, 'BbFx');
	const AURenderCallbackStruct input{[](void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames, AudioBufferList *data) -> OSStatus {
		for (UInt32 b = 0; b < data->mNumberBuffers; ++b)
			for (UInt32 i = 0; i < frames; ++i) static_cast<float *>(data->mBuffers[b].mData)[i] = 0.25f;
		return noErr;
	}, nullptr};
	CHECK(AudioUnitSetProperty(effect, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &input, sizeof(input)) == noErr);
	CHECK(AudioUnitInitialize(effect) == noErr);
	render(effect, 0); // fades in
	const float passed = render(effect, kFrames);
	CHECK(std::abs(passed - 0.25f) < 1e-4f, "the track's sound passes: %f", passed);

	auto midi = open(library, std::atoi(argv[5]), kAudioUnitType_MIDIProcessor, 'BbMi');
	const AUMIDIOutputCallbackStruct output{[](void *, const AudioTimeStamp *, UInt32, const MIDIPacketList *list) -> OSStatus {
		const MIDIPacket *p = &list->packet[0];
		for (UInt32 i = 0; i < list->numPackets; ++i, p = MIDIPacketNext(p)) sent.emplace_back(p->data, p->data + p->length);
		return noErr;
	}, nullptr};
	CHECK(AudioUnitSetProperty(midi, kAudioUnitProperty_MIDIOutputCallback, kAudioUnitScope_Global, 0, &output, sizeof(output)) == noErr);
	const OSStatus started = AudioUnitInitialize(midi);
	CHECK(started == noErr, "the MIDI effect starts: %d", int(started));
	CHECK(MusicDeviceMIDIEvent(midi, 0x90, 60, 100, 0) == noErr);
	CHECK(render(midi, 0) == 0);
	CHECK(MusicDeviceMIDIEvent(midi, 0x80, 60, 0, 0) == noErr);
	CHECK(render(midi, kFrames) == 0);
	for (const auto &m : sent) std::fprintf(stderr, "sent %02x %d %d\n", m[0], m.size() > 1 ? m[1] : -1, m.size() > 2 ? m[2] : -1);
	CHECK(sent.size() == 2 && sent[0][0] == 0x90 && sent[0][1] == 60 && sent[1][1] == 60, "%zu notes", sent.size());

	for (auto unit : {synth, effect, midi}) {
		CHECK(AudioUnitUninitialize(unit) == noErr);
		AudioComponentInstanceDispose(unit);
	}
	std::puts("ok");
	std::fflush(stdout);
	return 0; // not _Exit: the library must also survive the process's end, as in a DAW that quits
}
