// breadboard-mcp: an MCP server (stdio) for any AI agent on this computer. It holds no state: each tool call goes to an open
// Breadboard window through its socket (src/AgentSocket.h). Speaks MCP 2026-07-28 and, for older agents, the versions
// with an `initialize` handshake.
#include "AgentSocket.h"
#include "Platform.h"
#include "core/Util.h"

#include <choc/memory/choc_Base64.h>
#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <utility>
#include <vector>

#if defined(_WIN32)
#	include <fcntl.h>
#	include <io.h>
#	include <shellapi.h>
#endif

namespace fs = std::filesystem;
namespace platform = breadboard::platform;
using choc::value::createArray;
using choc::value::createObject;
using choc::value::Value;
using choc::value::ValueView;

namespace {

const char *const kModern = "2026-07-28";
const std::vector<std::string> kLegacy = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

const char *const kInstructions =
	"Breadboard is an audio plugin that runs Faust code live in the user's DAW or its own app. It is also the Build view of the Plugin Circuit plugin. Start each request with get_context: "
	"it says what the user sees and does right now, so you know what \"this\" means. Workflow: get_code, then set_code "
	"with the whole new program and the version you read; a compile error leaves the last working patch playing, so fix it and "
	"try again. Then use listen to check that it isn't silent, clipping or at the wrong pitch. The user hears every change at "
	"once: keep levels moderate and feedback below 1. Look up library functions with faust_docs instead of guessing. "
	"Instruments: declare options \"[nvoices:8]\"; and use controls named freq, gain and gate. Other sliders become DAW "
	"parameters; keep their names so automation survives. MIDI effects make no sound: they read held keys from checkboxes "
	"labelled [midi:key N], follow the song through [midi:start][midi:stop] and [midi:songpos] (sixteenths; it only advances if "
	"the program also uses a checkbox labelled [midi:clock]), and play notes with "
	"bargraphs labelled [midi:keyon N] whose value is the velocity, 0 to end the note; mark both [hidden:1]. In the app the notes "
	"play a test sound, and audio effects hear that sound when notes are played. Each window says in `accepts` which kinds "
	"(synth, effect, midi) it can run. The patch may get an interface of its own: read ui_guide, then use get_ui, set_ui and screenshot.";

// How a custom interface is written (ui/src/custom/api.ts)
const char *const kUiGuide = R"guide(# A custom interface for a Breadboard patch

One HTML document with everything in it: style, script, pictures as data: URLs. It runs in an isolated frame and can't load anything from outside (no CDN, no web fonts, no fetch). It goes along when the user publishes the patch as a plugin. Write plain HTML, CSS and JavaScript; Canvas and WebGL work.

Before your script runs there is a global `plugin`:

- plugin.params: the patch's controls, [{id, name, group, min, max, default, stepped}]. Refer to one by its name or id.
- plugin.value(name): its value now.
- plugin.begin(name), plugin.set(name, value), plugin.end(name): call begin when the user grabs a control, set while it moves, end when they let go, so the DAW records automation. set alone is a click.
- plugin.note(key, velocity 0..1), plugin.release(key): play the patch, for keys on the page. Release every note, also on pointercancel. An audio effect in a DAW ignores them.
- plugin.onState(state => { ... }): about 30 times a second. Draw from here.
  - state.values[id]: every control's value, also when the DAW or somebody else moves it. Show these, don't keep your own.
  - state.playing, state.tempo: the song.
  - state.levels: [left, right] peaks, 1 is full scale.
  - state.wave: Float32Array of the newest 2048 samples, mono.
  - state.spectrum: Float32Array of 1024 levels in dB, evenly spaced from 0 Hz to state.sampleRate / 2.
  - levels, wave and spectrum are null until the first sound arrives, and always in a published MIDI effect. Check before you draw.

Rules of thumb:
- <meta name="plugin-size" content="640x400"> sets the published plugin's window. In Breadboard the page gets whatever space there is, from about 320 pixels wide: lay it out to fit both, without scrolling if you can.
- Dark background, readable text, controls at least 32 pixels. Use pointer events with setPointerCapture. Show each value with its unit, and let a double click restore the default.
- When the code changes, the page is loaded again with the new controls. Read plugin.params instead of assuming ranges.
- After set_ui read `errors`, then take a screenshot and look at it.

A small one:

<!doctype html>
<meta name="plugin-size" content="420x220">
<style>body { margin: 0; padding: 16px; background: #0d0b10; color: #f7f6fb; font: 13px system-ui } label { display: block; margin: 12px 0 } input { width: 100% } canvas { width: 100%; height: 80px }</style>
<canvas id="scope"></canvas>
<div id="controls"></div>
<script>
for (const p of plugin.params) {
  const label = document.createElement("label")
  const slider = Object.assign(document.createElement("input"), { type: "range", min: p.min, max: p.max, step: p.stepped ? 1 : "any" })
  label.append(p.name, slider)
  document.getElementById("controls").append(label)
  slider.onpointerdown = () => plugin.begin(p.id)
  slider.oninput = () => plugin.set(p.id, slider.valueAsNumber)
  slider.onpointerup = slider.onpointercancel = () => plugin.end(p.id)
  plugin.onState((state) => { slider.value = state.values[p.id] })
}
const canvas = document.getElementById("scope"), pen = canvas.getContext("2d")
plugin.onState(({ wave }) => {
  canvas.hidden = !wave
  if (!wave) return
  canvas.width = canvas.clientWidth
  canvas.height = canvas.clientHeight
  pen.strokeStyle = "#a98fd5"
  pen.beginPath()
  wave.forEach((y, i) => pen.lineTo((i / wave.length) * canvas.width, (0.5 - y / 2) * canvas.height))
  pen.stroke()
})
</script>
)guide";

// The tools, as tools/list returns them
const char *const kTools = R"json([
{"name":"list_instances","title":"List open Breadboards","description":"Lists the open Breadboard windows: instance id, kind of patch (synth, effect or midi) and the kinds it accepts, host app, the running patch and its controls.",
 "inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_context","title":"See what the user is doing","description":"Returns what the user is doing in the window right now: the selected code and the cursor's line, how long ago they typed, the error they see, the control they turned last, the dialog that is open, and whether the song plays and how fast. Lines count from 1. `version` names the code: read it with get_code if it changed.",
 "inputSchema":{"type":"object","properties":{"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_code","title":"Read the Faust code","description":"Returns the Faust code in the editor, its version (needed by set_code), and the running patch's controls.",
 "inputSchema":{"type":"object","properties":{"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"set_code","title":"Replace the Faust code","description":"Replaces the whole program, compiles it and plays it at once. On a compile error returns the message; the last working patch keeps playing. Fails if the user edited the code since you read it.",
 "inputSchema":{"type":"object","properties":{"code":{"type":"string","description":"The complete Faust program"},"version":{"type":"string","description":"The version returned by get_code or the last set_code"},"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"required":["code","version"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":true,"openWorldHint":false}},
{"name":"set_control","title":"Turn a control","description":"Sets one of the running patch's controls, as if the user turned it.",
 "inputSchema":{"type":"object","properties":{"name":{"type":"string","description":"The control's name, from get_code"},"value":{"type":"number","description":"In the control's own range"},"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"required":["name","value"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"openWorldHint":false}},
{"name":"listen","title":"Measure the sound","description":"Records the plugin's live output and measures it: peak and RMS level, clipping, DC offset, spectral centroid and the strongest frequencies. Pass MIDI notes to play meanwhile (the user hears them): a synth plays them, a MIDI effect turns them into the notes listed in notesSent, and in the app an audio effect hears them as a test sound. In a DAW an audio effect is measured on whatever the host plays into it.",
 "inputSchema":{"type":"object","properties":{"seconds":{"type":"number","minimum":0.2,"maximum":10,"default":1},"notes":{"type":"array","items":{"type":"integer","minimum":0,"maximum":127},"maxItems":16,"description":"MIDI note numbers, 60 is middle C (261.6 Hz)"},"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":false,"openWorldHint":false}},
{"name":"ui_guide","title":"How to write an interface","description":"Explains how to write a custom interface for the patch, with knobs, keys and visualisers of your own. Read it before the first set_ui.",
 "inputSchema":{"type":"object","properties":{},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"get_ui","title":"Read the custom interface","description":"Returns the patch's custom interface as HTML, its version (needed by set_ui), and the errors it reported. Empty if there is none: the user then sees generic sliders.",
 "inputSchema":{"type":"object","properties":{"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"set_ui","title":"Replace the custom interface","description":"Replaces the patch's custom interface with an HTML page and shows it. Returns the errors it reported right away. Only do this when the user wants an interface; the generic sliders always stay available to them.",
 "inputSchema":{"type":"object","properties":{"html":{"type":"string","description":"The complete page, see ui_guide"},"version":{"type":"string","description":"The version returned by get_ui or the last set_ui"},"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"required":["html","version"],"additionalProperties":false},"annotations":{"readOnlyHint":false,"destructiveHint":true,"openWorldHint":false}},
{"name":"screenshot","title":"Look at the interface","description":"Takes a picture of the patch's interface as the user sees it, or of the whole Breadboard window.",
 "inputSchema":{"type":"object","properties":{"area":{"type":"string","enum":["interface","window"],"default":"interface","description":"interface or window"},"instance":{"type":"string","description":"From list_instances. Optional when one window is open."}},"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}},
{"name":"faust_docs","title":"Search the Faust libraries","description":"Searches the documentation of the Faust standard libraries Breadboard compiles with. Use a function name (moog_vcf, os.sawtooth) or words (stereo reverb).",
 "inputSchema":{"type":"object","properties":{"query":{"type":"string"}},"required":["query"],"additionalProperties":false},"annotations":{"readOnlyHint":true,"openWorldHint":false}}
])json";

struct Failure {
	int code;
	std::string message;
	Value data;
};
struct Block { // of a tool's answer
	std::string text; // or a PNG in base64
	bool png = false;
	Block(const char *t) : text(t) {}
	Block(std::string t, bool isPng = false) : text(std::move(t)), png(isPng) {}
};
struct ToolError {
	std::string message;
};

std::string textOf(const ValueView &object, const char *name) {
	return object.isObject() && object.hasObjectMember(name) ? object[name].getWithDefault<std::string>("") : std::string();
}

// ---- the windows ------------------------------------------------------------------------------------------------

std::vector<std::string> instances() {
	std::vector<std::string> out;
	const auto folder = breadboard::agent::socketFolder();
	std::error_code ec;
	if (!folder.empty())
		for (const auto &entry : fs::directory_iterator(platform::path(folder), ec)) out.push_back(platform::text(entry.path().filename()));
	std::sort(out.begin(), out.end());
	return out;
}

// Asks one window. Nothing if it is gone (its process crashed: the socket is removed).
std::optional<Value> ask(const std::string &instance, const ValueView &request) {
	namespace agent = breadboard::agent;
	const auto path = agent::socketFolder() + "/" + instance;
	const auto address = agent::addressOf(path);
	const auto window = address ? agent::openSocket() : agent::kNoSocket;
	if (window == agent::kNoSocket) return {};
	std::optional<std::string> line;
	if (connect(window, (const sockaddr *)&*address, sizeof(*address)) == 0) {
		if (agent::sendLine(window, choc::json::toString(request))) line = agent::receiveLine(window, 35000);
	} else if (agent::refused()) {
		agent::remove(path);
	}
	agent::closeSocket(window);
	if (!line) return {};
	return choc::json::parse(*line);
}

Value askChosen(const ValueView &arguments, const ValueView &request) {
	auto instance = textOf(arguments, "instance");
	const auto open = instances();
	if (instance.empty()) {
		std::vector<std::string> alive;
		for (const auto &i : open)
			if (ask(i, createObject({}, "command", "describe"))) alive.push_back(i);
		if (alive.empty()) throw ToolError{"No Breadboard window is open. Ask the user to open Breadboard in their DAW or as an app, or to click Build in Plugin Circuit."};
		if (alive.size() > 1) throw ToolError{"Several Breadboard windows are open: call list_instances and pass `instance`."};
		instance = alive[0];
	} else if (std::find(open.begin(), open.end(), instance) == open.end()) { // also keeps paths out
		throw ToolError{"There is no open instance \"" + instance + "\". Call list_instances."};
	}
	auto answer = ask(instance, request);
	if (!answer) throw ToolError{"Breadboard closed before it answered"};
	return std::move(*answer);
}

// ---- the Faust libraries' documentation -------------------------------------------------------------------------

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return s;
}

// libfaust-wasm.data holds the libraries as plain text, each function documented as
//   //------`(os.)sawtooth`------  then comment lines, then  //------
std::string libraries() {
	const auto file = fs::path("faust") / "libfaust-wasm.data";
	const auto own = plugincircuit::Paths::root() / "breadboard" / file, shipped = platform::resources() / file;
	for (const auto &path : {own, shipped})
		if (std::ifstream in{path, std::ios::binary}) return {std::istreambuf_iterator<char>(in), {}};
	return {};
}

std::string faustDocs(const std::string &query) {
	const auto text = libraries();
	if (text.empty()) throw ToolError{"The Faust libraries weren't found next to breadboard-mcp"};
	std::vector<std::string> words;
	std::string word;
	for (char c : lower(query) + " ") {
		if (std::isalnum((unsigned char)c) || c == '_') word += c;
		else if (!word.empty()) words.push_back(std::exchange(word, {}));
	}
	if (words.empty()) throw ToolError{"The query is empty"};

	struct Hit {
		int score;
		std::string doc;
	};
	std::vector<Hit> hits;
	size_t at = 0;
	auto nextLine = [&] {
		const auto end = std::min(text.find('\n', at), text.size());
		auto line = text.substr(at, end - at);
		at = std::min(end + 1, text.size());
		return line;
	};
	auto isRule = [](const std::string &line) { return line.rfind("//---", 0) == 0; };
	while (at < text.size()) {
		const auto head = nextLine();
		const auto open = head.find('`');
		if (!isRule(head) || open == std::string::npos) continue;
		const auto title = head.substr(open, head.rfind('`') - open + 1);
		std::string body;
		for (int lines = 0; at < text.size() && lines < 120; ++lines) {
			const auto line = nextLine();
			if (isRule(line) || line.rfind("//", 0) != 0) break;
			body += (line.size() > 3 ? line.substr(3) : "") + "\n";
		}
		const auto t = lower(title), b = lower(body);
		int score = 0;
		for (const auto &w : words) {
			// a whole name in the title: `(ve.)moog_vcf` for moog_vcf
			const auto found = t.find(w);
			auto edge = [&](size_t i) { return i >= t.size() || !(std::isalnum((unsigned char)t[i]) || t[i] == '_'); };
			if (found != std::string::npos) score += found > 0 && edge(found - 1) && edge(found + w.size()) ? 20 : 8;
			else if (b.find(w) != std::string::npos) score += 2;
			else score -= 6;
		}
		if (score > 0) hits.push_back({score, title + "\n" + body});
	}
	std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.score > b.score; });
	if (hits.empty()) return "Nothing found. Try fewer or other words.";
	std::string out;
	for (size_t i = 0; i < std::min<size_t>(hits.size(), 5); ++i) out += hits[i].doc + "\n";
	if (hits.size() > 5) {
		out += "More:";
		for (size_t i = 5; i < std::min<size_t>(hits.size(), 25); ++i) out += " " + hits[i].doc.substr(0, hits[i].doc.find('\n'));
	}
	return out;
}

// ---- tools ------------------------------------------------------------------------------------------------------

std::vector<Block> callTool(const std::string &name, const ValueView &arguments) {
	auto answered = [](const Value &answer) {
		if (const auto error = textOf(answer, "error"); !error.empty()) {
			const auto version = textOf(answer, "version");
			throw ToolError{version.empty() ? error : error + "\n(version " + version + ")"};
		}
		return choc::json::toString(answer);
	};
	auto need = [&](const char *key) {
		if (!arguments.isObject() || !arguments.hasObjectMember(key)) throw ToolError{std::string("Missing argument: ") + key};
		return arguments[key];
	};

	if (name == "list_instances") {
		auto list = choc::value::createEmptyArray();
		for (const auto &i : instances())
			if (auto answer = ask(i, createObject({}, "command", "describe"))) {
				answer->setMember("instance", i);
				list.addArrayElement(*answer);
			}
		if (list.size() == 0) return {"No Breadboard window is open."};
		return {choc::json::toString(list)};
	}
	if (name == "get_context") return {answered(askChosen(arguments, createObject({}, "command", "context")))};
	if (name == "get_code") {
		auto answer = askChosen(arguments, createObject({}, "command", "get"));
		const auto code = textOf(answer, "code");
		answer.setMember("code", "(in the next block)");
		return {answered(answer), code};
	}
	if (name == "set_code")
		return {answered(askChosen(arguments, createObject({}, "command", "set", "code", need("code"), "version", need("version"))))};
	if (name == "ui_guide") return {std::string(kUiGuide)};
	if (name == "get_ui") {
		auto answer = askChosen(arguments, createObject({}, "command", "getUi"));
		const auto html = textOf(answer, "html");
		answer.setMember("html", html.empty() ? "" : "(in the next block)");
		std::vector<Block> blocks{answered(answer)};
		if (!html.empty()) blocks.push_back(html);
		return blocks;
	}
	if (name == "set_ui")
		return {answered(askChosen(arguments, createObject({}, "command", "setUi", "html", need("html"), "version", need("version"))))};
	if (name == "screenshot") {
		const auto answer = askChosen(arguments, createObject({}, "command", "screenshot", "area", textOf(arguments, "area")));
		const auto png = textOf(answer, "png");
		if (png.empty()) return {answered(answer)};
		return {Block{png, true}};
	}
	if (name == "set_control")
		return {answered(askChosen(arguments, createObject({}, "command", "control", "name", need("name"), "value", need("value"))))};
	if (name == "listen") {
		auto request = createObject({}, "command", "listen");
		for (const char *key : {"seconds", "notes"})
			if (arguments.isObject() && arguments.hasObjectMember(key)) request.addMember(key, arguments[key]);
		return {answered(askChosen(arguments, request))};
	}
	if (name == "faust_docs") return {faustDocs(need("query").getWithDefault<std::string>(""))};
	throw Failure{-32602, "Unknown tool: " + name, {}};
}

// ---- MCP --------------------------------------------------------------------------------------------------------

Value serverInfo() {
	return createObject({}, "name", "breadboard", "title", "Plugin Circuit Breadboard", "version", BREADBOARD_VERSION);
}
Value capabilities() { return createObject({}, "tools", createObject({})); }

Value handle(const std::string &method, const ValueView &params) {
	// 2026-07-28 and later name their version in each request; older ones only in `initialize`
	std::string version;
	if (params.isObject() && params.hasObjectMember("_meta")) version = textOf(params["_meta"], "io.modelcontextprotocol/protocolVersion");
	const bool modern = !version.empty();
	if (modern && version != kModern)
		throw Failure{-32022, "Unsupported protocol version",
		              createObject({}, "supported", createArray(1, [](uint32_t) { return std::string(kModern); }), "requested", version)};
	auto result = createObject({});
	if (modern) {
		result.addMember("resultType", "complete");
		result.addMember("_meta", createObject({}, "io.modelcontextprotocol/serverInfo", serverInfo()));
	}
	auto cacheable = [&] {
		if (!modern) return;
		result.addMember("ttlMs", 3600000);
		result.addMember("cacheScope", "public");
	};

	if (method == "server/discover" && modern) {
		result.addMember("supportedVersions", createArray(1, [](uint32_t) { return std::string(kModern); }));
		result.addMember("capabilities", capabilities());
		result.addMember("instructions", kInstructions);
		cacheable();
	} else if (method == "initialize" && !modern) {
		const auto wanted = textOf(params, "protocolVersion");
		const bool known = std::find(kLegacy.begin(), kLegacy.end(), wanted) != kLegacy.end();
		result.addMember("protocolVersion", known ? wanted : kLegacy[0]);
		result.addMember("capabilities", capabilities());
		result.addMember("serverInfo", serverInfo());
		result.addMember("instructions", kInstructions);
	} else if (method == "ping" && !modern) {
	} else if (method == "tools/list") {
		result.addMember("tools", choc::json::parseValue(kTools));
		cacheable();
	} else if (method == "tools/call") {
		std::vector<Block> blocks;
		bool failed = false;
		try {
			blocks = callTool(textOf(params, "name"), params.isObject() && params.hasObjectMember("arguments") ? Value(params["arguments"]) : createObject({}));
		} catch (const ToolError &e) {
			blocks = {e.message};
			failed = true;
		}
		result.addMember("content", createArray(uint32_t(blocks.size()), [&](uint32_t i) {
			                 const auto &b = blocks[i];
			                 return b.png ? createObject({}, "type", "image", "data", b.text, "mimeType", "image/png") : createObject({}, "type", "text", "text", b.text);
		                 }));
		result.addMember("isError", failed);
	} else {
		throw Failure{-32601, "Method not found: " + method, {}};
	}
	return result;
}

// ---- the same tools as commands, for agents that have a terminal but no MCP server set up -----------------------

// an agent must not take half an answer for a whole one
int written() {
	if (std::cout.flush()) return 0;
	std::cerr << "The output couldn't be written\n";
	return 1;
}

int printGuide(const std::string &self) {
	std::cout << "# Breadboard\n\n" << kInstructions << "\n\n"
	          << "Run a tool with: '" << self << "' call <tool> [name=value]...\n"
	          << "- Text is taken as it is, lists as JSON (notes=[60,64]). name=@file takes the text from a file: use it for code.\n"
	          << "- The exit code is 1 if the tool reports an error.\n\n# Tools\n";
	const auto tools = choc::json::parseValue(kTools);
	for (const auto &tool : tools) {
		std::cout << "\n## " << textOf(tool, "name") << "\n" << textOf(tool, "description") << "\n";
		const auto properties = tool["inputSchema"]["properties"];
		for (uint32_t i = 0; i < properties.size(); ++i) {
			const auto p = properties.getObjectMemberAt(i);
			std::cout << "- " << p.name << " (" << textOf(p.value, "type") << ") " << textOf(p.value, "description") << "\n";
		}
	}
	return written();
}

Value argumentsFrom(const std::string &tool, const std::vector<std::string> &words) {
	auto out = createObject({});
	const auto tools = choc::json::parseValue(kTools);
	for (const auto &word : words) {
		const auto equals = word.find('=');
		if (equals == std::string::npos) throw ToolError{"Expected name=value, got: " + word};
		const auto name = word.substr(0, equals);
		auto value = word.substr(equals + 1);
		std::string type;
		for (const auto &t : tools)
			if (textOf(t, "name") == tool)
				if (const auto properties = t["inputSchema"]["properties"]; properties.hasObjectMember(name)) type = textOf(properties[name], "type");
		if (type.empty()) throw ToolError{tool + " takes no " + name};
		if (!value.empty() && value[0] == '@') {
			std::ifstream in(platform::path(value.substr(1)), std::ios::binary);
			if (!in) throw ToolError{"Can't read " + value.substr(1)};
			value.assign(std::istreambuf_iterator<char>(in), {});
		}
		try {
			out.setMember(name, type == "string" ? Value(value) : choc::json::parseValue(value));
		} catch (const choc::json::ParseError &) {
			throw ToolError{name + " must be of type " + type};
		}
	}
	return out;
}

int runTool(const std::vector<std::string> &words) {
	try {
		for (const auto &block : callTool(words[0], argumentsFrom(words[0], {words.begin() + 1, words.end()}))) {
			if (!block.png) {
				std::cout << block.text << "\n";
				continue;
			}
			std::vector<uint8_t> data;
			std::error_code ec;
			const auto file = fs::temp_directory_path(ec) / ("breadboard-" + std::to_string(platform::processId()) + ".png");
			std::ofstream out(file, std::ios::binary);
			if (!choc::base64::decodeToContainer(data, block.text) || !out.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size())))
				throw ToolError{"The picture couldn't be saved to " + platform::text(file)};
			std::cout << "Saved to " << platform::text(file) << "\n";
		}
		return written();
	} catch (const ToolError &e) {
		std::cerr << e.message << "\n";
	} catch (const Failure &e) {
		std::cerr << e.message << "\n";
	} catch (const std::exception &e) {
		std::cerr << e.what() << "\n";
	}
	return 1;
}

} // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
	// UTF-8 in and out, and no translated line ends: the protocol is lines of JSON
	for (auto *stream : {stdin, stdout, stderr}) _setmode(_fileno(stream), _O_BINARY);
	SetConsoleOutputCP(CP_UTF8);
	(void)argv;
	std::vector<std::string> words;
	LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (int i = 0; wide && i < argc; ++i) words.push_back(platform::text(wide[i]));
	const std::string self = words.empty() ? "breadboard-mcp" : words[0];
	if (!words.empty()) words.erase(words.begin());
#else
	const std::string self = argv[0];
	const std::vector<std::string> words(argv + 1, argv + argc);
#endif
	if (!words.empty()) {
		if (words[0] == "guide" && words.size() == 1) return printGuide(self);
		if (words[0] == "call" && words.size() > 1) return runTool({words.begin() + 1, words.end()});
		std::cerr << "usage: breadboard-mcp                                 an MCP server over stdio\n"
		             "       breadboard-mcp guide                           what the tools do\n"
		             "       breadboard-mcp call <tool> [name=value]...     runs one tool\n";
		return 2;
	}
	for (std::string line; std::getline(std::cin, line);) {
		if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
		auto reply = createObject({}, "jsonrpc", "2.0");
		auto fail = [&](int code, const std::string &message, const Value &data = {}) {
			auto error = createObject({}, "code", code, "message", message);
			if (!data.isVoid()) error.addMember("data", data);
			reply.addMember("error", error);
		};
		try {
			const auto message = choc::json::parse(line);
			if (!message.isObject() || textOf(message, "method").empty()) {
				fail(-32600, "Invalid request");
			} else if (!message.hasObjectMember("id")) {
				continue; // a notification
			} else {
				reply.addMember("id", message["id"]);
				reply.addMember("result", handle(textOf(message, "method"), message.hasObjectMember("params") ? Value(message["params"]) : createObject({})));
			}
		} catch (const Failure &e) {
			fail(e.code, e.message, e.data);
		} catch (const choc::json::ParseError &) {
			fail(-32700, "Parse error");
		} catch (const std::exception &e) {
			fail(-32603, e.what());
		}
		std::cout << choc::json::toString(reply) << std::endl; // one line: JSON escapes newlines
	}
}
