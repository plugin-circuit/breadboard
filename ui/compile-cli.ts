// bun compile-cli.ts <out-dir> <patch.dsp>...: compiles patches as the page does, to <out-dir>/<name>.wasm, and publishes
// them to <out-dir>/<name>.wclap/ (tests).
import { mkdir } from "node:fs/promises"
import { basename, join } from "node:path"
import * as faust from "@grame/faustwasm/dist/esm/index.js"
import { bundle, compile } from "./src/compile"

const [out, ...patches] = process.argv.slice(2)
if (!out || !patches.length) throw new Error("usage: bun compile-cli.ts <out-dir> <patch.dsp>...")
await mkdir(out, { recursive: true })

const modules = join(import.meta.dir, "node_modules")
const read = (path: string) => Bun.file(join(modules, path)).bytes()
const libfaust = await faust.instantiateFaustModuleFromFile(
  join(modules, "@grame/faustwasm/libfaust-wasm/libfaust-wasm.js"),
)
const compiler = new faust.FaustCompiler(new faust.LibFaust(libfaust))
const adapter = {
  single: await read("@faustwave/faustwasm-webclap/dist/faustwasm-webclap.wasm"),
  double: await read("@faustwave/faustwasm-webclap/dist/faustwasm-webclap-double.wasm"),
  threads: {
    single: await read("@faustwave/faustwasm-webclap/dist/faustwasm-webclap-threads.wasm"),
    double: await read("@faustwave/faustwasm-webclap/dist/faustwasm-webclap-threads-double.wasm"),
  },
}
for (const patch of patches) {
  const source = await Bun.file(patch).text()
  const name = basename(patch, ".dsp")
  const result = await compile(faust, compiler, adapter, source)
  await Bun.write(join(out, `${name}.wasm`), result.module)
  const published = await bundle(faust, compiler, adapter, source, `breadboard.test.${name}`)
  const folder = join(out, `${name}.wclap`)
  await mkdir(folder, { recursive: true })
  const unpack = Bun.spawn(["tar", "xzf", "-", "-C", folder], { stdin: published.bundle })
  if ((await unpack.exited) !== 0) throw new Error(`${name}: the bundle can't be unpacked`)
  console.log(`${basename(patch)}: ${result.name}, ${result.module.length} bytes`)
}
process.exit(0)
