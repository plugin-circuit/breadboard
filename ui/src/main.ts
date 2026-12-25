import { indentWithTab } from "@codemirror/commands"
import { EditorState, StateEffect, StateField } from "@codemirror/state"
import { Decoration, type DecorationSet, EditorView, keymap } from "@codemirror/view"
import { basicSetup } from "codemirror"
import arp from "../examples/arp.dsp" with { type: "text" }
import chord from "../examples/chord.dsp" with { type: "text" }
import echo from "../examples/echo.dsp" with { type: "text" }
import ladder from "../examples/ladder.dsp" with { type: "text" }
import pluck from "../examples/pluck.dsp" with { type: "text" }
import tremolo from "../examples/tremolo.dsp" with { type: "text" }
import type { Bundle, Kind } from "./compile"
import type { CompileReply, CompileRequest } from "./compiler.worker"
import { faust } from "./faust-language"
import { type AgentRequest, base64, type Control, host, type Phase } from "./host"
import { declared, setUpPublishing } from "./publish"

const byId = <T extends HTMLElement>(id: string) => {
  const element = document.getElementById(id)
  if (!element) throw new Error(`#${id} is missing`)
  return element as T
}
const statusLine = byId("status")
const errorBox = byId<HTMLPreElement>("error")
const auto = byId<HTMLInputElement>("auto")
const controlsBox = byId("controls")
const startDialog = byId<HTMLDialogElement>("start")

function say(text: string, kind: "" | "ok" | "error" = "") {
  statusLine.textContent = text
  statusLine.title = text
  statusLine.dataset.kind = kind
}
function showError(text: string) {
  errorBox.hidden = !text
  errorBox.textContent = text
  if (text) say("Not running: the last working version keeps playing", "error")
}

// --- the editor -------------------------------------------------------------------------------------------------

const markLine = StateEffect.define<number | null>()
const errorLine = StateField.define<DecorationSet>({
  create: () => Decoration.none,
  update(marks, transaction) {
    for (const effect of transaction.effects)
      if (effect.is(markLine)) {
        const line = effect.value
        if (line === null || line < 1 || line > transaction.state.doc.lines) return Decoration.none
        const at = transaction.state.doc.line(line).from
        return Decoration.set([Decoration.line({ class: "cm-error-line" }).range(at)])
      }
    return marks.map(transaction.changes)
  },
  provide: (field) => EditorView.decorations.from(field),
})
const theme = EditorView.theme(
  {
    "&": { color: "var(--c-text)", backgroundColor: "transparent" },
    ".cm-scroller": { fontFamily: "var(--f-mono)", fontSize: "13px", lineHeight: "1.6" },
    ".cm-content": { caretColor: "var(--c-text)" },
    ".cm-gutters": { backgroundColor: "transparent", color: "var(--c-text-faint)", border: "none" },
    ".cm-activeLine, .cm-activeLineGutter": { backgroundColor: "rgba(255, 255, 255, 0.03)" },
    "&.cm-focused .cm-selectionBackground, .cm-selectionBackground": { backgroundColor: "#47296e !important" },
    ".cm-cursor": { borderLeftColor: "var(--c-text)" },
    ".cm-error-line": { backgroundColor: "rgba(237, 140, 132, 0.14)" },
  },
  { dark: true },
)

const runKey = () => {
  run()
  return true
}
let typing: ReturnType<typeof setTimeout> | undefined
const editor = new EditorView({
  parent: byId("editor"),
  state: EditorState.create({
    extensions: [
      keymap.of([{ key: "Mod-Enter", run: runKey }, indentWithTab]),
      basicSetup,
      faust,
      theme,
      errorLine,
      EditorView.updateListener.of((update) => {
        if (!update.docChanged) return
        clearTimeout(typing)
        typing = setTimeout(() => {
          void host.draft(source()) // unfinished code is saved with the DAW project too
          if (auto.checked) run()
        }, 400)
      }),
    ],
  }),
})
const source = () => editor.state.doc.toString()
function setSource(text: string) {
  editor.dispatch({ changes: { from: 0, to: editor.state.doc.length, insert: text } })
  clearTimeout(typing)
}

// --- AI agents (docs: README.md, "Agents") -------------------------------------------------------------------------

// Names a text, so an agent can't overwrite code it hasn't read (FNV-1a)
function versionOf(text: string): string {
  let hash = 0x811c9dc5
  for (let i = 0; i < text.length; ++i) hash = Math.imul(hash ^ text.charCodeAt(i), 0x01000193)
  return (hash >>> 0).toString(16).padStart(8, "0")
}
let settled: ((error: string) => void) | null = null // the agent's code runs, or doesn't
let loaded = false // the plugin has the newest module: the next poll tells how it went

function finish(error: string) {
  loaded = false
  settled?.(error)
  settled = null
}

async function serve(request: AgentRequest) {
  const state = () => ({ code: source(), version: versionOf(source()) })
  if (request.command === "get") return host.agentReply(state())
  if (request.version !== versionOf(source()))
    return host.agentReply({ error: "The code has changed since you read it. Read it again, then make your change." })
  startDialog.close()
  setSource(request.code) // Cmd+Z brings the old code back
  void host.draft(request.code)
  const outcome = new Promise<string>((resolve) => {
    settled = resolve
  })
  loaded = false // an earlier load says nothing about this code
  run()
  say("An agent changed the code…")
  const error = await outcome
  if (!error) say("An agent changed the code (Cmd+Z undoes it)", "ok")
  return host.agentReply(
    error
      ? { error, version: versionOf(source()) }
      : { version: versionOf(source()), ...(misplaced && { warning: misplaced }) },
  )
}

// --- compiling --------------------------------------------------------------------------------------------------

const worker = new Worker("/compiler.worker.js", { type: "module" })
let latest = 0
let busy = false
let queued = false
let compiling = ""
let licences: string[] = []
let misplaced = "" // why the patch can't do its work in this plugin
const bundles = new Map<number, { resolve: (bundle: Bundle) => void; reject: (error: Error) => void }>()

function bundle(text: string, id: string): Promise<Bundle> {
  worker.postMessage({ id: ++latest, source: text, bundleAs: id } satisfies CompileRequest)
  return new Promise((resolve, reject) => bundles.set(latest, { resolve, reject }))
}

function run() {
  clearTimeout(typing)
  if (busy) {
    queued = true // only the newest code matters
    return
  }
  busy = true
  compiling = source()
  say("Compiling…")
  worker.postMessage({ id: ++latest, source: compiling } satisfies CompileRequest)
}

worker.onmessage = async ({ data }: MessageEvent<CompileReply>) => {
  const waiting = bundles.get(data.id)
  if (waiting) {
    bundles.delete(data.id)
    if (!data.ok) waiting.reject(new Error(data.error))
    else if ("bundle" in data) waiting.resolve(data)
    return
  }
  busy = false
  if (queued) {
    queued = false
    run()
    return
  }
  if (!data.ok || "bundle" in data) {
    if (data.ok) return
    showError(data.error)
    finish(data.error)
    const line = /:\s*(\d+)\s*:\s*ERROR/.exec(data.error)
    editor.dispatch({ effects: markLine.of(line ? Number(line[1]) : null) })
    return
  }
  showError("")
  editor.dispatch({ effects: markLine.of(null) })
  licences = data.licences
  misplaced = whyMisplaced(data.kind, data.voices)
  if (misplaced) say(misplaced, "error")
  else say(`Compiled in ${Math.round(data.ms)} ms${hello.app ? HINTS[data.kind] : ""}`, "ok")
  await host.load(compiling, data.name, base64(data.module))
  if (!busy) loaded = true
}
worker.onerror = (event) => {
  busy = false
  for (const { reject } of bundles.values()) reject(new Error("The Faust compiler didn't start"))
  bundles.clear()
  finish("The Faust compiler didn't start")
  showError(`The Faust compiler didn't start: ${event.message || "unknown error"}`)
}

// --- controls ---------------------------------------------------------------------------------------------------

let generation = 0
let revision = 0
let sliders: { input: HTMLInputElement; output: HTMLOutputElement; control: Control }[] = []
let held = -1 // the slider under the user's hand: its value is theirs

function showControls(controls: Control[]) {
  held = -1
  sliders = []
  controlsBox.replaceChildren()
  if (!controls.length) {
    const empty = document.createElement("p")
    empty.className = "empty"
    empty.textContent = "Sliders in your code show up here, and as parameters in the DAW."
    controlsBox.append(empty)
  }
  controls.forEach((control, index) => {
    const row = document.createElement("label")
    row.className = "control"
    const name = document.createElement("span")
    name.textContent = control.name
    const output = document.createElement("output")
    const input = document.createElement("input")
    input.type = "range"
    input.min = String(control.min)
    input.max = String(control.max)
    input.step = control.stepped ? "1" : "any"
    const slot = document.createElement("small")
    slot.textContent = control.slot < 0 ? "not automatable (all 32 used)" : `DAW parameter ${control.slot + 1}`
    const send = (phase: Phase) => void host.edit(generation, index, input.valueAsNumber, phase)
    const begin = () => {
      if (held === index) return
      held = index
      send("begin")
    }
    input.addEventListener("pointerdown", begin)
    input.addEventListener("input", () => {
      begin()
      send("update")
    })
    input.addEventListener("change", () => {
      begin()
      send("end")
      held = -1
    })
    input.addEventListener("pointerup", () => {
      if (held !== index) return // `change` came first
      send("end")
      held = -1
    })
    row.append(name, output, input, slot)
    controlsBox.append(row)
    sliders.push({ input, output, control })
  })
}

const bars = [...document.querySelectorAll<HTMLElement>("#meter i")]
const levels = [0, 0]
let failed = ""

async function poll() {
  try {
    const asked = loaded
    const state = await host.poll(generation, revision)
    if (state.published) published(state.published)
    if (state.agent) void serve(state.agent)
    if (state.source !== undefined) {
      revision = state.revision // the DAW loaded another state
      setSource(state.source)
      if (state.source) startDialog.close()
      say("Restored with the project", "ok")
    }
    if (state.controls) {
      generation = state.generation
      byId("patch").textContent = state.name
      showControls(state.controls)
    }
    sliders.forEach(({ input, output }, i) => {
      if (i !== held) input.value = String(state.values[i])
      output.textContent = state.texts[i] ?? ""
    })
    if (state.error !== failed) {
      failed = state.error
      showError(failed)
    }
    if (asked && !state.loading) finish(state.error)
    bars.forEach((bar, i) => {
      const level = Math.max(state.peak[i] ?? 0, (levels[i] ?? 0) * 0.85)
      levels[i] = level
      const db = 20 * Math.log10(Math.max(level, 1e-4))
      bar.style.setProperty("--off", `${Math.min(100, Math.max(0, (-db / 60) * 100))}%`)
    })
  } finally {
    setTimeout(poll, 40)
  }
}

// --- the on-screen keyboard -------------------------------------------------------------------------------------

function showKeyboard() {
  const box = byId("keys")
  const first = 48
  const count = 37
  const isBlack = (key: number) => [1, 3, 6, 8, 10].includes(key % 12)
  const whites = Array.from({ length: count }, (_, i) => first + i).filter((key) => !isBlack(key)).length
  const width = 100 / whites
  let left = 0
  for (let key = first; key < first + count; ++key) {
    const button = document.createElement("button")
    button.type = "button"
    button.tabIndex = -1
    button.dataset.key = String(key)
    button.ariaLabel = `Note ${key}`
    if (isBlack(key)) button.className = "black"
    button.style.left = `${isBlack(key) ? left - width * 0.3 : left}%`
    button.style.width = `${isBlack(key) ? width * 0.6 : width}%`
    if (!isBlack(key)) left += width
    box.append(button)
  }
  let playing: HTMLElement | null = null
  const play = (button: HTMLElement | null) => {
    if (button === playing) return
    if (playing) {
      playing.classList.remove("down")
      void host.note(Number(playing.dataset.key), 0, false)
    }
    playing = button
    if (button) {
      button.classList.add("down")
      void host.note(Number(button.dataset.key), 0.8, true)
    }
  }
  const under = (event: PointerEvent) =>
    document.elementFromPoint(event.clientX, event.clientY)?.closest<HTMLElement>("#keys button") ?? null
  box.addEventListener("pointerdown", (event) => {
    event.preventDefault()
    box.setPointerCapture(event.pointerId)
    play(under(event))
  })
  box.addEventListener("pointermove", (event) => {
    if (event.buttons) play(under(event))
  })
  for (const type of ["pointerup", "pointercancel", "lostpointercapture"] as const)
    box.addEventListener(type, () => play(null))
  window.addEventListener("blur", () => play(null))
  box.hidden = false
}

// --- start ------------------------------------------------------------------------------------------------------

const PLUGINS: Record<Kind, string> = { synth: "Breadboard", effect: "Breadboard FX", midi: "Breadboard MIDI" }
const KINDS: Record<Kind, string> = { synth: "a synth", effect: "an audio effect", midi: "a MIDI effect" }
const HINTS: Record<Kind, string> = {
  synth: "",
  effect: ". Play the keys to send it a test sound",
  midi: ". What it plays goes to a test sound",
}
// the first of each kind is what a new patch starts from
const EXAMPLES: Record<Kind, Record<string, string>> = {
  synth: { "Ladder Synth": ladder, Pluck: pluck },
  effect: { "Dub Echo": echo, Tremolo: tremolo },
  midi: { Arp: arp, Chord: chord },
}
const isKind = (text: string | undefined): text is Kind => text !== undefined && text in KINDS

const hello = await host.hello()
revision = hello.revision

function whyMisplaced(kind: Kind, voices: number): string {
  if (hello.app || kind === hello.home) return ""
  if (hello.home === "effect" && kind === "synth" && !voices) return "" // a plain generator sounds there too
  return `This code is ${KINDS[kind]}: load ${PLUGINS[kind]} in the DAW to use it`
}

function begin(text: string) {
  setSource(text) // Cmd+Z brings the old code back
  void host.draft(text)
  run()
}

const menu = byId<HTMLSelectElement>("examples")
menu.append(new Option("Examples", ""))
for (const [kind, examples] of Object.entries(EXAMPLES)) {
  if (!isKind(kind) || (!hello.app && kind !== hello.home)) continue
  const group = document.createElement("optgroup")
  group.label = { synth: "Synths", effect: "Audio effects", midi: "MIDI effects" }[kind]
  group.append(...Object.keys(examples).map((name) => new Option(name)))
  menu.append(group)
}
menu.addEventListener("change", () => {
  const text = Object.assign({}, ...Object.values(EXAMPLES))[menu.value] as string | undefined
  menu.value = ""
  if (text !== undefined) begin(text)
})
byId("run").addEventListener("click", run)
if (hello.app || hello.home !== "effect") showKeyboard()
byId("meter").hidden = !hello.app && hello.home === "midi" // it makes no sound

for (const button of startDialog.querySelectorAll<HTMLButtonElement>("[data-kind]")) {
  const kind = button.dataset.kind
  if (!isKind(kind)) continue
  button.disabled = !hello.app && kind !== hello.home
  button.addEventListener("click", () => {
    startDialog.close()
    begin(Object.values(EXAMPLES[kind])[0] ?? "")
  })
}
const others = (Object.keys(PLUGINS) as Kind[]).filter((kind) => kind !== hello.home)
byId("start-note").textContent = hello.app
  ? ""
  : `This is ${PLUGINS[hello.home]}. In a DAW, ${others.map((kind) => `${KINDS[kind]} needs ${PLUGINS[kind]}`).join(" and ")}.`
startDialog.addEventListener("cancel", (event) => {
  if (!source()) event.preventDefault() // nothing to go back to
})
byId("start-note").hidden = hello.app
function askKind(back: string) {
  byId("start-cancel").hidden = !source()
  byId("start-cancel").textContent = back
  startDialog.showModal()
}
byId("new").addEventListener("click", () => askKind("Cancel"))

const published = setUpPublishing(hello, {
  source,
  setSource: (text) => {
    setSource(text)
    void host.draft(text)
    run()
  },
  licences: () => licences,
  bundle,
  hash: versionOf,
})

const dialog = byId<HTMLDialogElement>("connect")
byId("helper").textContent = hello.helper
byId("config").textContent = JSON.stringify({ mcpServers: { breadboard: { command: hello.helper } } }, null, 2)
byId("agents").addEventListener("click", () => dialog.showModal())
for (const button of dialog.querySelectorAll<HTMLButtonElement>("[data-copy]"))
  button.addEventListener("click", () => {
    getSelection()?.selectAllChildren(byId(button.dataset.copy ?? ""))
    document.execCommand("copy") // the clipboard API needs a secure origin
    button.textContent = "Copied"
  })

setSource(hello.source)
// the app opens with the last patch and asks each time; a DAW project just goes on
if (!hello.source || (hello.app && hello.firstTime))
  askKind(`Continue with ${declared(source(), "name") || "the last patch"}`)
if (!hello.source) say("")
else if (source() !== hello.compiled) run()
else say("Restored with the project", "ok")
void poll()
