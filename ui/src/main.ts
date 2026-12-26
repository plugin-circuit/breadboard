import { indentWithTab } from "@codemirror/commands"
import { html } from "@codemirror/lang-html"
import { syntaxHighlighting } from "@codemirror/language"
import { EditorState, StateEffect, StateField, Transaction } from "@codemirror/state"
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
import starter from "./custom/starter.html" with { type: "text" }
import { colours, faust } from "./faust-language"
import { type AgentRequest, base64, type Control, host, type Phase, type UserContext } from "./host"
import { setUpInterface } from "./interface"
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
  byId("sound-note").textContent = text ? "Has an error" : "How it sounds"
  byId("sound-note").dataset.kind = text ? "error" : ""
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
        if (update.transactions.some((t) => t.annotation(Transaction.userEvent))) typedAt = performance.now()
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

// --- the parts: the plugin as it looks, and the code of its sound or graphics when the user opens it --------------------

type Panel = "" | "sound" | "graphics"
const PANELS: Record<Panel, string> = { "": "Plugin", sound: "Sound code", graphics: "Graphics code" }
let panel: Panel = ""

let drawing: ReturnType<typeof setTimeout> | undefined
const pageEditor = new EditorView({
  parent: byId("page-editor"),
  state: EditorState.create({
    extensions: [
      keymap.of([indentWithTab]),
      basicSetup,
      html(),
      syntaxHighlighting(colours),
      theme,
      EditorView.updateListener.of((update) => {
        if (!update.docChanged || !update.transactions.some((t) => t.annotation(Transaction.userEvent))) return
        clearTimeout(drawing)
        drawing = setTimeout(() => ui.write(pageEditor.state.doc.toString()), 400)
      }),
    ],
  }),
})

function open(next: Panel) {
  panel = next
  document.body.dataset.panel = next
  byId("back").hidden = !next
  const shown = next === "sound" ? editor : next === "graphics" ? pageEditor : null
  shown?.requestMeasure() // it had no size while hidden
  shown?.focus()
}
for (const button of document.querySelectorAll<HTMLButtonElement>("[data-panel]"))
  button.addEventListener("click", () => open(button.dataset.panel === "sound" ? "sound" : "graphics"))
byId("back").addEventListener("click", () => open(""))
open("")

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

let typedAt = 0
let turned: { control: string; at: number } | null = null
const secondsSince = (time: number) => Math.round((performance.now() - time) / 1000)

function userContext(): UserContext {
  const { doc, selection } = editor.state
  const { from, to, head, empty } = selection.main
  const open = document.querySelector<HTMLDialogElement>("dialog[open]")
  return {
    view: open?.querySelector("h2")?.textContent ?? PANELS[panel],
    cursorLine: doc.lineAt(head).number,
    ...(!empty && {
      selection: { fromLine: doc.lineAt(from).number, toLine: doc.lineAt(to).number, text: doc.sliceString(from, to) },
    }),
    ...(typedAt && { typedSecondsAgo: secondsSince(typedAt) }),
    ...(turned && { turned: { control: turned.control, secondsAgo: secondsSince(turned.at) } }),
    ...(!errorBox.hidden && { shownError: errorBox.textContent ?? "" }),
    interface: ui.now().view,
    ...(ui.errors().length && { interfaceErrors: ui.errors() }),
  }
}

async function serve(request: AgentRequest) {
  const state = () => ({ code: source(), version: versionOf(source()) })
  if (request.command === "get") return host.agentReply(state())
  if (request.command === "context") return host.agentReply({ version: state().version, user: userContext() })
  if (request.command === "screenshot") return host.screenshot(ui.screenshot(request.area ?? ""))
  const page = () => ({ version: versionOf(ui.now().ui) })
  if (request.command === "getUi") return host.agentReply({ ...page(), html: ui.now().ui, errors: ui.errors() })
  if (request.command === "setUi") {
    if (request.version !== versionOf(ui.now().ui))
      return host.agentReply({ error: "The interface has changed since you read it. Read it again with get_ui." })
    startDialog.close()
    const errors = await ui.set(request.html)
    say("An agent changed the interface", errors.length ? "error" : "ok")
    return host.agentReply({ ...page(), errors })
  }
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

const worker = new Worker("compiler.worker.js", { type: "module" })
let latest = 0
let busy = false
let queued = false
let compiling = ""
let licences: string[] = []
let misplaced = "" // why the patch can't do its work in this plugin
const bundles = new Map<number, { resolve: (bundle: Bundle) => void; reject: (error: Error) => void }>()

function bundle(text: string, id: string): Promise<Bundle> {
  const page = ui.page() || undefined
  worker.postMessage({
    id: ++latest,
    source: text,
    bundleAs: id,
    ...(page !== undefined && { page }),
  } satisfies CompileRequest)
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
    slot.textContent =
      control.slot < 0
        ? "not automatable (all 32 used)"
        : `${hello.embedded ? "Macro" : "DAW parameter"} ${control.slot + 1}`
    const send = (phase: Phase) => {
      turned = { control: control.name, at: performance.now() }
      void host.edit(generation, index, input.valueAsNumber, phase)
    }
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
      if (state.interface) ui.restore(state.interface)
      if (state.source) startDialog.close()
      say("Restored with the project", "ok")
    }
    if (state.controls) {
      generation = state.generation
      byId("patch").textContent = state.name
      showControls(state.controls)
      ui.patch(state.controls, state.generation)
    }
    ui.news(state)
    sliders.forEach(({ input, output }, i) => {
      if (i !== held) input.value = String(state.values[i])
      const at = (input.valueAsNumber - Number(input.min)) / (Number(input.max) - Number(input.min))
      input.style.setProperty("--fill", `${at * 100}%`)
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
const ABOUT: Record<string, string> = {
  "Ladder Synth": "Two detuned saws through a ladder filter",
  Pluck: "A plucked string",
  "Dub Echo": "A delay that gets darker with each repeat",
  Tremolo: "Moves the volume up and down",
  Arp: "Plays the notes of a chord one after the other",
  Chord: "Plays a chord for each key",
}
const isKind = (text: string | undefined): text is Kind => text !== undefined && text in KINDS

const hello = await host.hello()
const PLUGINS: Record<Kind, string> = hello.embedded
  ? { synth: "Plugin Circuit Synth", effect: "Plugin Circuit FX", midi: "Plugin Circuit MIDI" }
  : { synth: "Breadboard", effect: "Breadboard FX", midi: "Breadboard MIDI" }
document.body.toggleAttribute("data-embedded", Boolean(hello.embedded))
revision = hello.revision
const ui = setUpInterface({
  levels: () => [levels[0] ?? 0, levels[1] ?? 0],
  canPlay: hello.app || hello.home !== "effect",
})
ui.onTurned((control) => {
  turned = { control, at: performance.now() }
})
ui.onChanged((now) => {
  byId("graphics-kind").textContent =
    now.view === "custom" ? "Your own design" : now.shape === "auto" ? "Sliders" : `Sliders, ${now.shape}`
  if (now.view === "custom" && !now.ui) return ui.write(starter)
  if (pageEditor.state.doc.toString() === now.ui) return
  clearTimeout(drawing)
  pageEditor.dispatch({ changes: { from: 0, to: pageEditor.state.doc.length, insert: now.ui } })
})
showError("")
ui.restore(hello.interface)
if (!hello.app && hello.home === "midi") byId("visual").hidden = true // it makes no sound

function whyMisplaced(kind: Kind, voices: number): string {
  if (hello.app || kind === hello.home) return ""
  if (hello.home === "effect" && kind === "synth" && !voices) return "" // a plain generator sounds there too
  return `This code is ${KINDS[kind]}: load ${PLUGINS[kind]} in the DAW to use it`
}

function begin(text: string) {
  setSource(text) // Cmd+Z brings the old code back
  void host.draft(text)
  ui.newPatch()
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
if (!hello.embedded && (hello.app || hello.home !== "effect")) showKeyboard()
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
if (hello.embedded) {
  // the DAW track has settled the kind: choose what to start from
  byId("start-title").textContent =
    `Start your ${{ synth: "synth", effect: "effect", midi: "MIDI effect" }[hello.home]} from`
  startDialog.querySelector(".kinds")?.replaceChildren(
    ...Object.entries(EXAMPLES[hello.home]).map(([name, code]) => {
      const button = document.createElement("button")
      button.type = "button"
      button.dataset.example = name
      const title = document.createElement("b")
      title.textContent = name
      const about = document.createElement("span")
      about.textContent = ABOUT[name] ?? ""
      button.append(title, about)
      button.addEventListener("click", () => {
        startDialog.close()
        begin(code)
      })
      return button
    }),
  )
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
  hasPage: () => Boolean(ui.page()),
  bundle,
  hash: versionOf,
})

const dialog = byId<HTMLDialogElement>("connect")
const windows = navigator.platform.startsWith("Win")
const command = windows ? `"${hello.helper}"` : `'${hello.helper.replaceAll("'", "'\\''")}'`
byId("instructions").textContent =
  `Connect to ${hello.embedded ? "Breadboard, the Build view of my Plugin Circuit window" : "Breadboard, the window"} where I'm writing an audio plugin in Faust on this computer.

1. Run this in a terminal and read what it prints. It explains the tools${windows ? " (in PowerShell, put & in front of each command)" : ""}:
   ${command} guide
2. See what I'm doing, then read my code:
   ${command} call get_context
   ${command} call get_code
3. Tell me in a sentence or two what the patch does, and ask what I'd like to change.

Run get_context again before each request of mine, as I keep working in the window. It must stay open${hello.embedded ? " on Build" : ""}.
The same program is an MCP server (stdio, no arguments). Offer to add it under the name "breadboard" for next time, but ask me before you change any settings. If you have no terminal, I need to add it for you.`
byId("helper").textContent = hello.helper
byId("config").textContent = JSON.stringify({ mcpServers: { breadboard: { command: hello.helper } } }, null, 2)
byId("agents").addEventListener("click", () => dialog.showModal())
for (const button of dialog.querySelectorAll<HTMLButtonElement>("[data-copy]"))
  button.addEventListener("click", () => {
    // the clipboard API needs a secure origin, and a closed <details> can't be selected
    const text = document.createElement("textarea")
    text.value = byId(button.dataset.copy ?? "").textContent ?? ""
    dialog.append(text)
    text.select()
    const copied = document.execCommand("copy")
    text.remove()
    button.focus()
    button.textContent = copied ? "Copied" : "Couldn't copy: see Details"
  })

setSource(hello.source)
// the app opens with the last patch and asks each time; a DAW project just goes on
if (!hello.source || (hello.app && hello.firstTime))
  askKind(`Continue with ${declared(source(), "name") || "the last patch"}`)
if (!hello.source) say("")
else if (hello.embedded && !hello.playing) say("Run it to hear it in place of the loaded plugin")
else if (source() !== hello.compiled) run()
else say("Restored with the project", "ok")
void poll()
ui.start()
