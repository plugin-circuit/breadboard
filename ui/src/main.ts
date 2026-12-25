import { indentWithTab } from "@codemirror/commands"
import { EditorState, StateEffect, StateField } from "@codemirror/state"
import { Decoration, type DecorationSet, EditorView, keymap } from "@codemirror/view"
import { basicSetup } from "codemirror"
import echo from "../examples/echo.dsp" with { type: "text" }
import ladder from "../examples/ladder.dsp" with { type: "text" }
import pluck from "../examples/pluck.dsp" with { type: "text" }
import tremolo from "../examples/tremolo.dsp" with { type: "text" }
import type { CompileReply, CompileRequest } from "./compiler.worker"
import { faust } from "./faust-language"
import { type AgentRequest, base64, type Control, host, type Phase } from "./host"

const byId = <T extends HTMLElement>(id: string) => {
  const element = document.getElementById(id)
  if (!element) throw new Error(`#${id} is missing`)
  return element as T
}
const statusLine = byId("status")
const errorBox = byId<HTMLPreElement>("error")
const auto = byId<HTMLInputElement>("auto")
const controlsBox = byId("controls")

function say(text: string, kind: "" | "ok" | "error" = "") {
  statusLine.textContent = text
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
  return host.agentReply(error ? { error, version: versionOf(source()) } : { version: versionOf(source()) })
}

// --- compiling --------------------------------------------------------------------------------------------------

const worker = new Worker("/compiler.worker.js", { type: "module" })
let latest = 0
let busy = false
let queued = false
let compiling = ""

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
  busy = false
  if (queued) {
    queued = false
    run()
    return
  }
  if (!data.ok) {
    showError(data.error)
    finish(data.error)
    const line = /:\s*(\d+)\s*:\s*ERROR/.exec(data.error)
    editor.dispatch({ effects: markLine.of(line ? Number(line[1]) : null) })
    return
  }
  showError("")
  editor.dispatch({ effects: markLine.of(null) })
  say(`Compiled in ${Math.round(data.ms)} ms`, "ok")
  await host.load(compiling, data.name, base64(data.module))
  if (!busy) loaded = true
}
worker.onerror = (event) => {
  busy = false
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
    if (state.agent) void serve(state.agent)
    if (state.source !== undefined) {
      revision = state.revision // the DAW loaded another state
      setSource(state.source)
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

const hello = await host.hello()
revision = hello.revision
const examples: Record<string, string> = hello.instrument
  ? { "Ladder Synth": ladder, Pluck: pluck }
  : { "Dub Echo": echo, Tremolo: tremolo }
const menu = byId<HTMLSelectElement>("examples")
menu.append(new Option("Examples", ""), ...Object.keys(examples).map((name) => new Option(name)))
menu.addEventListener("change", () => {
  const text = examples[menu.value]
  menu.value = ""
  if (text === undefined) return
  setSource(text) // Cmd+Z brings the old code back
  void host.draft(text)
  run()
})
byId("run").addEventListener("click", run)
if (hello.instrument) showKeyboard()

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

setSource(hello.source || (hello.instrument ? ladder : echo))
if (source() !== hello.compiled) run()
else say("Restored with the project", "ok")
void poll()
