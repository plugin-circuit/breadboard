// Builds the page into <out>: our code bundled, Faust copied as it is (LGPL-2.1: separate, replaceable, unminified).
import { cp, mkdir, rm } from "node:fs/promises"
import { dirname, join, resolve } from "node:path"

const out = resolve(process.argv[2] ?? "dist")
const here = import.meta.dir
const packageDir = (name: string) => join(here, "node_modules", name)

await rm(out, { recursive: true, force: true })
await mkdir(join(out, "faust"), { recursive: true })

const built = await Bun.build({
  entrypoints: [join(here, "src/main.ts"), join(here, "src/compiler.worker.ts")],
  outdir: out,
  target: "browser",
  minify: true,
  naming: "[name].[ext]",
})
// what runs in front of a custom interface: plain scripts, put into its page as text
const scripts = await Bun.build({
  entrypoints: [join(here, "src/custom/frame.ts"), join(here, "src/custom/published.ts")],
  outdir: out,
  target: "browser",
  format: "iife",
  minify: true,
  naming: "[name].[ext]",
})
if (!scripts.success) throw new AggregateError(scripts.logs, "The custom interface's scripts don't build")
if (!built.success) throw new AggregateError(built.logs, "The page doesn't build")

const copy = (from: string, to: string) => cp(from, join(out, to), { recursive: true })
const faust = packageDir("@grame/faustwasm")
const adapter = packageDir("@faustwave/faustwasm-webclap")
await Promise.all([
  copy(join(here, "src/index.html"), "index.html"),
  copy(join(here, "src/style.css"), "style.css"),
  copy(join(faust, "dist/esm/index.js"), "faust/index.js"),
  ...["js", "wasm", "data"].map((x) =>
    copy(join(faust, `libfaust-wasm/libfaust-wasm.${x}`), `faust/libfaust-wasm.${x}`),
  ),
  copy(join(faust, "COPYING.txt"), "faust/COPYING.txt"),
  copy(join(here, "src/faust-notice.txt"), "faust/NOTICE.txt"),
  copy(join(adapter, "dist/faustwasm-webclap.wasm"), "adapter/single.wasm"),
  copy(join(adapter, "dist/faustwasm-webclap-double.wasm"), "adapter/double.wasm"),
  copy(join(adapter, "dist/faustwasm-webclap-threads.wasm"), "adapter/threads-single.wasm"),
  copy(join(adapter, "dist/faustwasm-webclap-threads-double.wasm"), "adapter/threads-double.wasm"),
  copy(join(adapter, "dist/THIRD-PARTY-NOTICES-threads.md"), "adapter/THIRD-PARTY-NOTICES-threads.md"),
  copy(join(adapter, "LICENSE"), "adapter/LICENSE"),
  copy(join(adapter, "dist/THIRD-PARTY-NOTICES.md"), "adapter/THIRD-PARTY-NOTICES.md"),
])
console.log(`page built in ${dirname(join(out, "index.html"))}`)
