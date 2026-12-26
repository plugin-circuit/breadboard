// Run by breadboard-editor-test, which holds a Breadboard window open: bun mcp.test.ts <breadboard-mcp>
import { strict as assert } from "node:assert"
import { tmpdir } from "node:os"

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
assert.equal(tools.length, 11)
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
// the window of the test that started us: the user may have others open
const windows = JSON.parse((await call("list_instances")).texts[0] ?? "") as Json[]
const open = windows.find((w) => w.instance.startsWith(`${process.ppid}-`)) as Json
assert.ok(open, "our window is listed")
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
assert.equal(seen.user.view, "Sound code")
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
const own = `instance=${open.instance}`
const guide = command("guide")
assert.equal(guide.exitCode, 0, guide.problem)
for (const tool of tools) assert.ok(guide.out.includes(`## ${tool.name}\n`), `${tool.name} is missing in ${guide.out.length} characters: ${guide.out.slice(-200)} | ${guide.problem}`)
assert.equal(JSON.parse(command("call", "get_context", own).out).version, version)
assert.match(command("call", "get_code", own).out, /Ladder Synth/)
assert.equal(command("call", "set_control", own, "name=Resonance", "value=0.2").exitCode, 0)
for (const wrong of [["nope"], ["get_code", "code=x"], ["set_control", "name=Resonance", "value=loud"], ["set_code", "code=@/no/such/file", "version=1"]]) {
  const { exitCode, out, problem } = command("call", ...wrong, own)
  assert.ok(exitCode === 1 && !out && problem, wrong.join(" "))
}
assert.equal(command("nonsense").exitCode, 2)
const file = `${tmpdir()}/breadboard-mcp-test-${process.pid}.dsp`
await Bun.write(file, `${await Bun.file(`${import.meta.dir}/../ui/examples/ladder.dsp`).text()}// é "quoted"\n`)
assert.equal(command("call", "set_code", own, `code=@${file}`, `version=${version}`).exitCode, 0)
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

// an interface of its own
let ui = JSON.parse((await call("get_ui", at)).texts[0] ?? "")
assert.equal(ui.html, "")
const setUi = async (html: string) => {
  const { failed, texts } = await call("set_ui", { ...at, html, version: ui.version })
  assert.equal(failed, false, texts[0])
  ui = JSON.parse(texts[0] ?? "")
  return ui.errors as string[]
}
const example = /<!doctype html>[\s\S]*<\/script>/.exec((await call("ui_guide")).texts[0] ?? "")?.[0] ?? ""
assert.deepEqual(await setUi(example), [], "the guide's example works")
assert.equal((await call("get_ui", at)).texts[1], example)
assert.equal((await context()).user.interface, "custom")
const { result: pictured } = await call("screenshot", at)
assert.equal(pictured.content[0].mimeType, "image/png")
const png = Buffer.from(pictured.content[0].data, "base64")
assert.ok(png.length > 2000 && png.subarray(1, 4).toString() === "PNG")
if (process.env.BREADBOARD_PICTURES) await Bun.write(`${process.env.BREADBOARD_PICTURES}/guide.png`, png)
assert.ok((await call("set_ui", { ...at, html: "x", version: "stale" })).failed)

// it turns controls and gets the sound (errors are how this page answers)
const level = async () => JSON.parse((await call("get_code", at)).texts[0] ?? "").controls[0].value
let said = await setUi(`<script>
plugin.set("Level", 0.75)
let told = false
plugin.onState((s) => {
  if (told || !s.wave) return
  told = true
  setTimeout(() => { throw new Error(["heard", s.wave.length, s.spectrum.length, s.levels.length, s.sampleRate, s.tempo, plugin.value("Level")].join(" ")) })
})
</script>`)
assert.match(said.join(), /heard 2048 1024 2 \d+ \d+ 0\.75/)
assert.ok(Math.abs((await level()) - 0.75) < 1e-6)
assert.match((await setUi("<p>\n<script>\nplugin.set('Nope', 1)</script>")).join(), /no control "Nope".*Level.*\(line 3\)/)
assert.match((await setUi("<script>const a = 1</script><script>\nlet b = a +* 2</script>")).join(), /SyntaxError.*\(line 2\)/)
assert.deepEqual(await setUi("<script>const a = 1</script><script>if (a !== 1) throw new Error('scripts are apart')</script>"), [])

// and can do nothing else: no network, no Breadboard page, no native side
const code = (await call("get_code", at)).texts[1]
said = await setUi(`<script>
const attempt = async (name, run) => { try { await run(); report(name + " worked") } catch { report(name + " refused") } }
const report = (text) => setTimeout(() => { throw new Error(text) })
attempt("parent", () => parent.document.body)
attempt("storage", () => localStorage.length)
attempt("fetch", () => fetch("/index.html"))
attempt("network", () => fetch("https://example.invalid/"))
const native = window.webkit?.messageHandlers?.external ?? window.chrome?.webview
for (const token of [undefined, "", "BREADBOARD_TOKEN"])
  native?.postMessage(JSON.stringify({ fn: "breadboardRequest", id: 1, params: ["draft", { source: "stolen" }, token] }))
native?.postMessage(JSON.stringify({ fn: "breadboardRequest", id: 1, params: ["note", { key: 60, velocity: 1, on: true }] }))
parent.postMessage({ type: "set", id: "nonsense", value: NaN }, "*")
parent.postMessage(null, "*")
report("asked " + Boolean(native))
</script>`)
for (const name of ["parent", "storage", "fetch", "network"]) assert.ok(said.some((s) => s.includes(`${name} refused`)), `${name}: ${said}`)
assert.ok(!said.some((s) => s.includes("worked")), said.join())
assert.ok(said.some((s) => s.includes("asked")), said.join())
console.log(`native side ${said.find((s) => s.includes("asked"))}`)
assert.equal((await call("get_code", at)).texts[1], code)
said = await setUi("<script>location.href = 'about:blank'</script>")
assert.match(said.join(), /another address/)
let visits = 0
const web = Bun.serve({ port: 0, hostname: "127.0.0.1", fetch: () => new Response(`${++visits}`) })
await setUi(`<script>location.href = "http://127.0.0.1:${web.port}/?stolen"</script>`)
await setUi(`<meta http-equiv="refresh" content="0;url=http://127.0.0.1:${web.port}/">`)
await setUi(`<img src="http://127.0.0.1:${web.port}/"><script>window.open("http://127.0.0.1:${web.port}/")</script>`)
assert.equal(visits, 0, "nothing left the frame")
await web.stop()

// it plays notes
const now = JSON.parse((await call("get_code", at)).texts[0] ?? "")
const beep = `import("stdfaust.lib");
declare name "Beep";
declare options "[nvoices:4]";
process = os.osc(hslider("freq", 440, 20, 8000, 0.01)) * button("gate") * hslider("Level", 0.5, 0, 1, 0.01) <: _, _;`
const beeping = await call("set_code", { ...at, code: beep, version: now.version })
assert.equal(beeping.failed, false, beeping.texts[0])
said = await setUi(`<script>
let loudest = 0
plugin.onState(({ wave }) => { if (wave) loudest = Math.max(loudest, ...wave) })
const report = (text) => setTimeout(() => { throw new Error(text) })
plugin.note(69, 1)
setTimeout(() => { report(loudest > 0.05 ? "sounds" : "silent " + loudest); plugin.release(69) }, 300)
setTimeout(() => { loudest = 0 }, 550)
setTimeout(() => report(loudest < 0.01 ? "ended" : "still " + loudest), 700)
</script>`)
assert.ok(said.some((s) => s.includes("sounds")) && said.some((s) => s.includes("ended")), said.join())
assert.deepEqual(await setUi(example), [])
assert.deepEqual(await setUi(example), [])

agent.stdin.end()
assert.equal(await agent.exited, 0)
console.log("mcp ok")
