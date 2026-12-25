# Plugin Circuit Breadboard

Write an instrument or effect in [Faust](https://faust.grame.fr) inside the DAW and hear it on the track while you type.
Prototype, macOS only. Proprietary: all rights reserved.

## Build

Needs CMake, Ninja, Bun, and the `plugin` repo checked out next to this one (or `-DBREADBOARD_PLUGIN_SOURCE_DIR=...`):
its `plugincircuit-core` hosts the compiled patches.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build -L breadboard     # "gui" tests open a window
(cd ui && bun run check)
```

`build/plugins` holds `Breadboard.clap`, `.vst3`, `.component` (each with the instrument and the effect) and the
standalones `Breadboard.app` and `Breadboard FX.app`.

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

## Faust's licence

Faust is LGPL-2.1. Its files are copied unmodified to `Resources/breadboard/faust/` and loaded at runtime, never bundled
into our code. Files of the same name in `~/Library/Application Support/Plugin Circuit/breadboard/faust/` are used
instead, so users can run their own build. Before a release: publish the exact source of the version we ship.
