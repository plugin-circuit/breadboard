// Faust source -> WCLAP module. Shared by the page's worker and the command line (compile-cli.ts).
import { compilePlugin } from "@faustwave/faustwasm-webclap"
import type * as FaustWasm from "@grame/faustwasm"

export type Adapter = { single: Uint8Array; double: Uint8Array }
export type Compiled = { module: Uint8Array<ArrayBuffer>; name: string; instrument: boolean }

export async function compile(
  faust: typeof FaustWasm,
  compiler: FaustWasm.FaustCompiler,
  adapter: Adapter,
  source: string,
): Promise<Compiled> {
  const built = await compilePlugin(
    faust,
    compiler,
    adapter,
    source,
    { id: "studio.plugincircuit.breadboard.patch" },
    { args: "-ftz 2", name: "Patch" },
  )
  return { module: built.module, name: built.info.name, instrument: built.faust.inputs === 0 }
}
