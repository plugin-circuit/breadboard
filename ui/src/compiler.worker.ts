// Runs the Faust compiler off the page's thread. Faust itself is loaded at runtime from /faust/ (never bundled), so
// it can be replaced: see faust/NOTICE.txt.
import type * as FaustWasm from "@grame/faustwasm"
import { type Adapter, type Bundle, bundle, type Compiled, compile } from "./compile"

export type CompileRequest = { id: number; source: string; bundleAs?: string; page?: string } // bundleAs: a plugin id; page: its HTML
export type CompileReply =
  | ({ id: number; ok: true; ms: number } & Compiled)
  | ({ id: number; ok: true } & Bundle)
  | { id: number; ok: false; error: string }

// faustwasm looks for `window` to tell a browser from Node
Object.assign(globalThis, { window: globalThis })

const base = new URL("./", self.location.href).href
const bytes = async (path: string) => {
  const response = await fetch(base + path)
  if (!response.ok) throw new Error(`${path} is missing (${response.status})`)
  return new Uint8Array(await response.arrayBuffer())
}

async function start() {
  const url = `${base}faust/index.js`
  const faust = (await import(url)) as typeof FaustWasm
  const [module, single, double, threadsSingle, threadsDouble, licence] = await Promise.all([
    faust.instantiateFaustModuleFromFile(`${base}faust/libfaust-wasm.js`),
    bytes("adapter/single.wasm"),
    bytes("adapter/double.wasm"),
    bytes("adapter/threads-single.wasm"),
    bytes("adapter/threads-double.wasm"),
    bytes("adapter/LICENSE"),
  ])
  const adapter: Adapter = {
    single,
    double,
    threads: { single: threadsSingle, double: threadsDouble },
    licence: new TextDecoder().decode(licence),
  }
  return { faust, adapter, compiler: new faust.FaustCompiler(new faust.LibFaust(module)) }
}
const ready = start()
ready.catch(() => {}) // reported by the first request

const post = (reply: CompileReply, transfer: Transferable[] = []) =>
  (self as unknown as Worker).postMessage(reply, transfer)

async function answer({ id, source, bundleAs, page }: CompileRequest) {
  // WebKitGTK (2.52) sometimes finishes a WebAssembly.compile() without waking the worker, which then sleeps forever:
  // about once in 10,000 times. A timer wakes it.
  const awake = setInterval(() => {}, 50)
  try {
    const { faust, adapter, compiler } = await ready
    const t0 = performance.now()
    if (bundleAs !== undefined) {
      const custom =
        page === undefined ? undefined : { html: page, script: new TextDecoder().decode(await bytes("published.js")) }
      const result = await bundle(faust, compiler, adapter, source, bundleAs, custom)
      post({ id, ok: true, ...result }, [result.bundle.buffer])
      return
    }
    const result = await compile(faust, compiler, adapter, source)
    post({ id, ok: true, ...result, ms: performance.now() - t0 }, [result.module.buffer])
  } catch (e) {
    post({ id, ok: false, error: e instanceof Error ? e.message : String(e) })
  } finally {
    clearInterval(awake)
  }
}

// one at a time: there is one compiler
let last = Promise.resolve()
self.onmessage = ({ data }: MessageEvent<CompileRequest>) => {
  last = last.then(() => answer(data))
}
