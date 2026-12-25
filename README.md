# Plugin Circuit Breadboard

Write a synth, audio effect or MIDI effect in [Faust](https://faust.grame.fr) inside the DAW and hear it on the track while you type.
Prototype, macOS only. Licensed under the [GNU AGPL, version 3](LICENSE).
The examples a patch starts from are under [MIT-0](ui/examples/LICENSE): what you make from them is yours.
So is the script that a published custom interface contains ([MIT-0](ui/src/custom/LICENSE)).

## Build

Needs CMake, Ninja, Bun, and the `plugin` repo checked out next to this one (or `-DBREADBOARD_PLUGIN_SOURCE_DIR=...`):
its `plugincircuit-core` hosts the compiled patches.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build -L breadboard -j4 # silent; "gui" tests need a logged-in session, but show no window
(cd ui && bun run check)
```

`build/plugins` holds `Breadboard.clap`, `.vst3`, `.component` (each holds Breadboard, Breadboard FX and Breadboard MIDI)
and the standalone `Breadboard.app`.

## Synth, audio effect, MIDI effect

The window first asks what to build and starts from an example. What a patch is follows from its code (`src/Patch.h`).

- **The app** runs all three in one window. A built-in test sound (`src/Preview.h`) plays the notes a MIDI effect sends
  and feeds an audio effect when you play keys. It has no audio input and no MIDI output, and its song always runs at
  120 BPM.
- **In a DAW** the track decides what a plugin may be, so there is one plugin for each kind in the same bundle.

## Publish

"Publish" makes the patch a threaded WCLAP of its own (`ui/src/publish.ts`): saved as `<Name>.wclap.tar.gz`, or uploaded to Plugin
Circuit (`POST /v1/uploads`, see the website repo's `docs/API.md`).

- Name, author, version, description and licence are written into the code as `declare` lines.
- The plugin's id is `breadboard.<author>.<name>`: the same name and author again is a new version of the same plugin.
- `LICENSE` in the bundle holds the notices of the Faust libraries and the adapter. The dialog lists library licences
  that may set terms for the plugin.
- The address is `PLUGINCIRCUIT_API`, by default the local website server `http://127.0.0.1:7790`. Like the website, it
  has no real accounts yet: the username isn't checked.

## How it works

1. The page (`ui/`, in a webview) compiles Faust to a WCLAP in a worker: `@grame/faustwasm`, then
   `@faustwave/faustwasm-webclap`.
2. A loader thread compiles the WCLAP to native code (Wasmtime, through wclap-bridge).
3. The audio thread fades the old patch out and the new one in, without locks (`src/Plugin.h`). Notes held down play on.
   If the code doesn't compile, the last working patch keeps playing.

- **Parameters:** the DAW sees 32 fixed parameters. A control keeps its parameter for as long as it's in the code; one
  whose line is gone gives it up only when no unused parameter is left.
- **Values:** what the user turned stays when the code changes; what is still at its default follows the code.
- **State:** the DAW project holds the code and the compiled patch, so it plays without opening the editor.
- **Output:** limited to +6 dBFS, NaN and infinity become silence.

## Interface

Next to the code the patch shows its interface (`ui/src/interface.ts`):

- **Generic:** a slider per control, and if you like a live waveform or spectrum of the output.
- **Custom:** an HTML page that a connected agent wrote. It reads and turns the controls, plays notes, and gets levels,
  waveform and spectrum about 30 times a second through a global `plugin` (`ui/src/custom/api.ts`).

Both are saved with the DAW project. "Publish" takes the custom page along while Custom is chosen; levels, waveform and
spectrum don't reach it in the published plugin yet.

A project can bring a page somebody else wrote, so it runs isolated: a sandboxed frame without network access, which can't
reach the rest of the window. The native side answers only requests with a secret that the frame can't read
(`src/Editor_mac.mm`).

## Agents (MCP)

Any AI agent on the same Mac that speaks [MCP](https://modelcontextprotocol.io) over stdio can work on the patch in an
open Breadboard window. "Agents" in the window copies instructions the user pastes into the agent, which then connects by
itself; the MCP command and its JSON are under "Details". The program is `breadboard-mcp`, in `Contents/MacOS` of every
bundle. Without arguments it is an MCP server. An agent with a terminal needs no setup: `breadboard-mcp guide` explains the
tools, `breadboard-mcp call <tool> [name=value]...` runs one.

| Tool | |
| --- | --- |
| `list_instances` | the open windows, across all DAWs and the app |
| `get_context` | what the user does: selected code, cursor, error on screen, control turned last, open dialog, song playing |
| `get_code`, `set_code` | read the program; replace, compile and play it, or get the compiler's error |
| `set_control` | turn a control |
| `listen` | play notes and measure the output: level, clipping, strongest frequencies, the notes a MIDI effect sent |
| `ui_guide` | how to write a custom interface |
| `get_ui`, `set_ui` | read the custom interface; replace and show it, with the errors it reported |
| `screenshot` | a picture of the interface or the whole window |
| `faust_docs` | search the Faust libraries' documentation |

- `set_code` needs the version `get_code` returned, so an agent can't overwrite what the user typed since. Cmd+Z undoes
  an agent's change.
- `breadboard-mcp` (`mcp/main.cpp`) keeps no state and has no network access. It reaches the windows through Unix sockets
  in `/tmp/plugincircuit-breadboard-<uid>/`, which only this user can open (`src/AgentSocket.h`).
- The window must be open: the compiler runs in its page.
- It speaks MCP 2026-07-28 and the older versions with an `initialize` handshake.
- Agents that only run on the web can't launch it; they would need a hosted relay.
- A DAW that sandboxes its plugins may block the socket; the app is unaffected. Not tested in DAWs yet.

## The plugin adapter

What turns compiled Faust into a WCLAP is [our fork](https://github.com/plugin-circuit/faustwasm-webclap/tree/plugin-circuit)
of `faustwasm-webclap` (MIT), which adds the threaded build. Its package is in `ui/vendor/`, named after the fork's commit:
`npm run build && npm pack` there makes it.

## Faust's licence

Faust is LGPL-2.1. Its files are copied unmodified to `Resources/breadboard/faust/` and loaded at runtime, never bundled
into our code. Files of the same name in `~/Library/Application Support/Plugin Circuit/breadboard/faust/` are used
instead, so users can run their own build. Before a release: publish the exact source of the version we ship.
