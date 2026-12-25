// Run by breadboard-editor-test, which holds a Breadboard window open: bun mcp.test.ts <breadboard-mcp>
import { strict as assert } from "node:assert"

type Json = { [key: string]: any }
const helper = process.argv[2] ?? ""
const agent = Bun.spawn([helper], { stdin: "pipe", stdout: "pipe" })
const reader = agent.stdout.getReader()
let buffered = ""
async function readLine(): Promise<Json> {
  while (!buffered.includes("\n")) {
    const { value, done } = await reader.read()
    if (done) throw new Error("breadboard-mcp quit")
    buffered += new TextDecoder().decode(value)
  }
  const end = buffered.indexOf("\n")
  const line = buffered.slice(0, end)
  buffered = buffered.slice(end + 1)
  return JSON.parse(line)
}
const send = (message: string) => {
  agent.stdin.write(`${message}\n`)
  agent.stdin.flush()
}
let id = 0
async function rpc(method: string, params: Json): Promise<Json> {
  send(JSON.stringify({ jsonrpc: "2.0", id: ++id, method, params }))
  const reply = await readLine()
  assert.equal(reply.id, id)
  assert.equal(reply.jsonrpc, "2.0")
  return reply
}
const meta = (version = "2026-07-28") => ({ _meta: { "io.modelcontextprotocol/protocolVersion": version, "io.modelcontextprotocol/clientCapabilities": {} } })
const call = async (name: string, args: Json = {}, extra: Json = meta()) => {
  const { result } = await rpc("tools/call", { name, arguments: args, ...extra })
  return { failed: result.isError as boolean, texts: result.content.map((c: Json) => c.text) as string[], result }
}

// today's protocol
const found = (await rpc("server/discover", meta())).result
assert.deepEqual(found.supportedVersions, ["2026-07-28"])
assert.equal(found.resultType, "complete")
assert.equal((await rpc("tools/list", meta("1900-01-01"))).error.code, -32022)
const { tools, ttlMs } = (await rpc("tools/list", meta())).result
assert.equal(tools.length, 6)
assert.ok(ttlMs > 0 && tools.every((t: Json) => t.inputSchema.type === "object"))

// agents with the older handshake
assert.ok((await rpc("server/discover", {})).error)
const hello = (await rpc("initialize", { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "t", version: "1" } })).result
assert.equal(hello.protocolVersion, "2025-06-18")
send(JSON.stringify({ jsonrpc: "2.0", method: "notifications/initialized" })) // no reply
assert.equal((await rpc("tools/list", {})).result.resultType, undefined)
assert.equal((await call("list_instances", {}, {})).failed, false)

// nonsense
assert.equal((await rpc("no/such", meta())).error.code, -32601)
send("{nope")
assert.equal((await readLine()).error.code, -32700)
assert.equal((await rpc("tools/call", { name: "nope", ...meta() })).error.code, -32602)
assert.ok((await call("get_code", { instance: "../../etc/passwd" })).failed)

// read, write, hear
const [open] = JSON.parse((await call("list_instances")).texts[0] ?? "")
assert.equal(open.kind, "synth")
assert.deepEqual(open.accepts, ["synth"])
const at = { instance: open.instance }
const first = await call("get_code", at)
const version = JSON.parse(first.texts[0] ?? "").version
assert.match(first.texts[1] ?? "", /Ladder Synth/)

const tone = (factor: number) => `import("stdfaust.lib");
declare name "Agent – tone ♪";
declare options "[nvoices:4]";
freq = hslider("freq", 440, 20, 8000, 0.01);
gain = hslider("gain", 0.5, 0, 1, 0.01);
gate = button("gate");
level = hslider("Level", 0.5, 0, 1, 0.01);
process = os.osc(freq * ${factor}) * gain * level * en.asr(0.01, 1, 0.05, gate) <: _, _;
`
assert.ok((await call("set_code", { ...at, code: tone(1), version: "stale" })).failed, "unread code isn't overwritten")
let set = await call("set_code", { ...at, code: tone(1), version })
assert.equal(set.failed, false, set.texts[0])
let state = JSON.parse(set.texts[0] ?? "")
assert.equal(state.controls[0].name, "Level")
assert.equal((await call("get_code", at)).texts[1], tone(1), "the text survives the round trip")

const pitch = async () => JSON.parse((await call("listen", { ...at, seconds: 0.5, notes: [69] })).texts[0] ?? "")
let heard = await pitch()
assert.ok(Math.abs(heard.strongest[0].hz - 440) < 5, JSON.stringify(heard))
assert.ok(Math.abs(heard.peakDb - 20 * Math.log10(0.8 * 0.5)) < 1, JSON.stringify(heard))

assert.equal((await call("set_control", { ...at, name: "Level", value: 0.05 })).failed, false)
assert.ok((await pitch()).peakDb < heard.peakDb - 15)
assert.ok((await call("set_control", { ...at, name: "Nope", value: 1 })).failed)

// a mistake: the message comes back, the last patch plays on, and the version returned allows the fix
set = await call("set_code", { ...at, code: `${tone(1)}\noops ((`, version: state.version })
assert.ok(set.failed && /ERROR/.test(set.texts[0] ?? ""), set.texts[0])
const next = /\(version (\w+)\)/.exec(set.texts[0] ?? "")?.[1]
assert.ok((await pitch()).strongest.length > 0)
set = await call("set_code", { ...at, code: tone(2), version: next })
assert.equal(set.failed, false, set.texts[0])
state = JSON.parse(set.texts[0] ?? "")
assert.ok(Math.abs(state.controls[0].value - 0.05) < 1e-6, "the turned control stays")
heard = await pitch()
assert.ok(Math.abs(heard.strongest[0].hz - 880) < 5, JSON.stringify(heard))

assert.match((await call("faust_docs", { query: "moog_vcf" })).texts[0] ?? "", /^`\(ve\.\)moog_vcf`[\s\S]*res/)
assert.match((await call("faust_docs", { query: "stereo reverb" })).texts[0] ?? "", /reverb/i)

agent.stdin.end()
assert.equal(await agent.exited, 0)
console.log("mcp ok")
