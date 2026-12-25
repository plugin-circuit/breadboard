// Runs the Faust compiler off the page's thread. Faust itself is loaded at runtime from /faust/ (never bundled), so
// it can be replaced: see faust/NOTICE.txt.
import type * as FaustWasm from "@grame/faustwasm"
import { type Adapter, compile } from "./compile"

export type CompileRequest = { id: number; source: string }
export type CompileReply =
  | { id: number; ok: true; module: Uint8Array<ArrayBuffer>; name: string; instrument: boolean; ms: number }
  | { id: number; ok: false; error: string }

// faustwasm looks for `window` to tell a browser from Node
Object.assign(globalThis, { window: globalThis })

const base = new URL("/", self.location.href).href
const bytes = async (path: string) => {
  const response = await fetch(base + path)
  if (!response.ok) throw new Error(`${path} is missing (${response.status})`)
  return new Uint8Array(await response.arrayBuffer())
}

async function start() {
  const url = `${base}faust/index.js`
  const faust = (await import(url)) as typeof FaustWasm
  const [module, single, double] = await Promise.all([
    faust.instantiateFaustModuleFromFile(`${base}faust/libfaust-wasm.js`),
    bytes("adapter/single.wasm"),
    bytes("adapter/double.wasm"),
  ])
  const adapter: Adapter = { single, double }
  return { faust, adapter, compiler: new faust.FaustCompiler(new faust.LibFaust(module)) }
}
const ready = start()
ready.catch(() => {}) // reported by the first request

const post = (reply: CompileReply, transfer: Transferable[] = []) =>
  (self as unknown as Worker).postMessage(reply, transfer)

self.onmessage = async ({ data }: MessageEvent<CompileRequest>) => {
  const { id, source } = data
  try {
    const { faust, adapter, compiler } = await ready
    const t0 = performance.now()
    const result = await compile(faust, compiler, adapter, source)
    post({ id, ok: true, ...result, ms: performance.now() - t0 }, [result.module.buffer])
  } catch (e) {
    post({ id, ok: false, error: e instanceof Error ? e.message : String(e) })
  }
}
