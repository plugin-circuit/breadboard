// Faust source -> WCLAP module. Shared by the page's worker and the command line (compile-cli.ts).
import { compilePlugin, librariesUsed, libraryNotices, pluginPackage, tar, toCheck } from "@faustwave/faustwasm-webclap"
import { notices } from "@faustwave/faustwasm-webclap/notices"
import type * as FaustWasm from "@grame/faustwasm"

export type Kind = "synth" | "effect" | "midi"
export type Adapter = { single: Uint8Array; double: Uint8Array }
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
) => compilePlugin(faust, compiler, adapter, source, { id }, { args: "-ftz 2", name: "Patch" })

export async function compile(
  faust: typeof FaustWasm,
  compiler: FaustWasm.FaustCompiler,
  adapter: Adapter,
  source: string,
): Promise<Compiled> {
  const built = await build(faust, compiler, adapter, source, "studio.plugincircuit.breadboard.patch")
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
): Promise<Bundle> {
  const built = await build(faust, compiler, adapter, source, id)
  const { name, vendor, version } = built.info
  const licence = [
    `${name} ${version}, by ${vendor}`,
    `Licence: ${built.declared.license ?? "not stated"}`,
    "It contains the following third-party code.",
    notices,
    libraryNotices(built.faust, built.effect),
  ].join("\n\n")
  const packed = new Blob([tar(pluginPackage(built.module, licence)) as Uint8Array<ArrayBuffer>])
  const zipped = await new Response(packed.stream().pipeThrough(new CompressionStream("gzip"))).arrayBuffer()
  return {
    bundle: new Uint8Array(zipped),
    plugin: { id, name, vendor, version, features: built.description.features ?? [] },
  }
}
