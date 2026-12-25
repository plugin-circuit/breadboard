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
assert.equal(tools.length, 7)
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

// what the user does (breadboard-editor-test selected line 2 and turned Cutoff)
const context = async () => JSON.parse((await call("get_context", at)).texts[0] ?? "")
let seen = await context()
assert.equal(seen.version, version)
assert.equal(seen.user.view, "Code editor")
assert.deepEqual(seen.user.selection, { fromLine: 2, toLine: 2, text: 'declare name "Ladder Synth";' })
assert.equal(seen.user.turned.control, "Cutoff")
assert.ok(seen.user.turned.secondsAgo < 60)
assert.equal(seen.user.shownError, undefined)
assert.equal(typeof seen.song.playing, "boolean")

// the same tools as commands
const command = (...words: string[]) => {
  const { exitCode, stdout, stderr } = Bun.spawnSync([helper, ...words])
  return { exitCode, out: stdout.toString(), problem: stderr.toString() }
}
const guide = command("guide")
assert.equal(guide.exitCode, 0)
for (const tool of tools) assert.ok(guide.out.includes(`## ${tool.name}\n`), tool.name)
assert.equal(JSON.parse(command("call", "get_context", `instance=${open.instance}`).out).version, version)
assert.match(command("call", "get_code").out, /Ladder Synth/)
assert.equal(command("call", "set_control", "name=Resonance", "value=0.2").exitCode, 0)
for (const wrong of [["nope"], ["get_code", "code=x"], ["set_control", "name=Resonance", "value=loud"], ["set_code", "code=@/no/such/file", "version=1"]]) {
  const { exitCode, out, problem } = command("call", ...wrong)
  assert.ok(exitCode === 1 && !out && problem, wrong.join(" "))
}
assert.equal(command("nonsense").exitCode, 2)
const file = `${process.env.TMPDIR ?? "/tmp"}/breadboard-mcp-test-${process.pid}.dsp`
await Bun.write(file, `${await Bun.file(`${import.meta.dir}/../ui/examples/ladder.dsp`).text()}// é "quoted"\n`)
assert.equal(command("call", "set_code", `code=@${file}`, `version=${version}`).exitCode, 0)
await Bun.file(file).delete()
const written = await call("get_code", at)
assert.match(written.texts[1] ?? "", /\/\/ é "quoted"\n$/)
const version2 = JSON.parse(written.texts[0] ?? "").version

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
let set = await call("set_code", { ...at, code: tone(1), version: version2 })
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
seen = await context()
assert.ok(/ERROR/.test(seen.user.shownError), "the agent sees the error on screen")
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
