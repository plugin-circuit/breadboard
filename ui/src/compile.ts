// Faust source -> WCLAP module. Shared by the page's worker and the command line (compile-cli.ts).
import { compilePlugin, librariesUsed, libraryNotices, pluginPackage, tar, toCheck } from "@faustwave/faustwasm-webclap"
import { threadsNotices } from "@faustwave/faustwasm-webclap/notices"
import type * as FaustWasm from "@grame/faustwasm"
import { customDocument, sizeOf } from "./custom/document"

export type Kind = "synth" | "effect" | "midi"
type Precisions = { single: Uint8Array; double: Uint8Array }
// Published plugins are threaded: a host can play them on an instance of their own, so work on the main thread never
// holds up the sound. Breadboard's own player takes the single-threaded ones: they compile and swap faster.
export type Adapter = Precisions & { threads?: Precisions; licence?: string } // licence: its text, for bundles
export type Compiled = {
  module: Uint8Array<ArrayBuffer>
  name: string
  kind: Kind
  voices: number
  licences: string[] // libraries under a licence that asks something of the plugin, or that isn't known
}
export type Bundle = {
  bundle: Uint8Array<ArrayBuffer> // .wclap.tar.gz
  plugin: { id: string; name: string; vendor: string; version: string; features: string[] }
}

const build = (
  faust: typeof FaustWasm,
  compiler: FaustWasm.FaustCompiler,
  adapter: Adapter,
  source: string,
  id: string,
  gui?: { width: number; height: number },
) => compilePlugin(faust, compiler, adapter, source, { id, gui }, { args: "-ftz 2", name: "Patch" })

export async function compile(
  faust: typeof FaustWasm,
  compiler: FaustWasm.FaustCompiler,
  adapter: Adapter,
  source: string,
): Promise<Compiled> {
  const { single, double } = adapter
  const built = await build(faust, compiler, { single, double }, source, "studio.plugincircuit.breadboard.patch")
  const features = built.description.features ?? []
  return {
    module: built.module,
    name: built.info.name,
    kind: features.includes("note-effect") ? "midi" : features.includes("audio-effect") ? "effect" : "synth",
    voices: built.voices ?? 0,
    licences: librariesUsed(built.faust, built.effect).flatMap(({ what, licence }) =>
      licence && toCheck(licence) ? [`${what} (${licence})`] : [],
    ),
  }
}

/** The patch as a plugin of its own, for Plugin Circuit and other WCLAP hosts. Name, author, version: its `declare`s. */
export async function bundle(
  faust: typeof FaustWasm,
  compiler: FaustWasm.FaustCompiler,
  adapter: Adapter,
  source: string,
  id: string,
  page?: { html: string; script: string }, // its own interface, and custom/published.ts built
): Promise<Bundle> {
  if (!adapter.threads) throw new Error("The threaded plugin adapter is missing")
  const built = await build(faust, compiler, adapter, source, id, page && sizeOf(page.html))
  const { name, vendor, version } = built.info
  const licence = [
    `${name} ${version}, by ${vendor}`,
    `Licence: ${built.declared.license ?? "not stated"}`,
    "It contains the following third-party code.",
    `# faustwasm-webclap, the plugin adapter\n\n${adapter.licence ?? ""}`,
    threadsNotices,
    libraryNotices(built.faust, built.effect),
  ].join("\n\n")
  const files = new Map<string, Uint8Array>()
  if (page) {
    const text = customDocument(page.html, page.script, { BREADBOARD_DESCRIPTION: built.description })
    files.set("index.html", new TextEncoder().encode(text))
  }
  const packed = new Blob([tar(pluginPackage(built.module, licence, files)) as Uint8Array<ArrayBuffer>])
  const zipped = await new Response(packed.stream().pipeThrough(new CompressionStream("gzip"))).arrayBuffer()
  return {
    bundle: new Uint8Array(zipped),
    plugin: { id, name, vendor, version, features: built.description.features ?? [] },
  }
}
