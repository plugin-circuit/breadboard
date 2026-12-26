// The patch's interface: the generic sliders with a live view of the sound, or a page of its own that an agent wrote.
// A custom page may come with somebody else's DAW project, so it runs in a sandboxed frame of an opaque origin: it
// can't touch this page, load anything, or (Editor_mac.mm, `token`) talk to the plugin except through the messages below.
import { customDocument, withScriptsApart } from "./custom/document"
import type { FromFrame, ToFrame } from "./custom/frame"
import { isShape, SHAPES, slidersPage } from "./custom/sliders"
import { spectrumOf } from "./custom/spectrum"
import { type Control, host, type Interface, type Poll, type Screenshot } from "./host"

const get = <T extends HTMLElement>(id: string) => document.getElementById(id) as T
const isView = (text: string): text is Interface["view"] => text === "generic" || text === "custom"
const isVisual = (text: string): text is Interface["visual"] => ["off", "wave", "spectrum"].includes(text)

export function setUpInterface(options: { levels: () => [number, number]; canPlay: boolean }) {
  const box = get("custom")
  const empty = get("custom-empty")
  const problem = get("custom-error")
  const visual = get<HTMLSelectElement>("visual")
  const shape = get<HTMLSelectElement>("shape")
  const canvas = get<HTMLCanvasElement>("scope")
  const tabs = [...document.querySelectorAll<HTMLButtonElement>("[data-view]")]
  let now: Interface = { ui: "", view: "generic", visual: "off", shape: "auto" }
  let controls: Control[] = []
  let generation = 0
  let frame: HTMLIFrameElement | null = null
  let errors: string[] = []
  let answered = false
  const gestures = new Map<number, number>() // control index -> its value
  const keys = new Set<number>()

  const showErrors = () => {
    problem.hidden = !errors.length
    problem.textContent = errors.join("\n")
  }
  const fail = (text: string) => {
    if (errors.length >= 10 || errors.includes(text)) return
    errors.push(text.slice(0, 500))
    showErrors()
  }

  function closeFrame() {
    for (const [index, value] of gestures) void host.edit(generation, index, value, "end")
    for (const key of keys) void host.note(key, 0, false)
    gestures.clear()
    keys.clear()
    frame?.remove()
    frame = null
  }

  async function openFrame() {
    closeFrame()
    errors = []
    showErrors()
    empty.hidden = Boolean(now.ui)
    if (now.view !== "custom" || !now.ui) return
    const next = document.createElement("iframe")
    next.title = "Custom interface"
    next.setAttribute("sandbox", "allow-scripts")
    frame = next
    const script = await frameScript
    if (frame !== next) return // replaced meanwhile
    const params = controls.map(({ id, name, group, min, max, def, stepped }) => ({
      id,
      name,
      group,
      min,
      max,
      default: def,
      stepped,
    }))
    const { page, scripts } = withScriptsApart(now.ui)
    next.srcdoc = customDocument(page, script, { BREADBOARD_PARAMS: params, BREADBOARD_SCRIPTS: scripts })
    // A link or a script can take the frame elsewhere (index.html's policy keeps it from loading anything there). Then our
    // script is gone from it and doesn't answer.
    next.addEventListener("load", () => {
      if (frame !== next) return
      answered = false
      next.contentWindow?.postMessage("there?", "*")
      setTimeout(() => {
        if (frame !== next || answered) return
        closeFrame()
        fail("The page went to another address and was closed")
      }, 500)
    })
    box.append(next)
  }

  window.addEventListener("message", ({ source, data }: MessageEvent<FromFrame>) => {
    if (!frame || source !== frame.contentWindow || typeof data !== "object" || data === null) return
    if (data.type === "here") {
      answered = true
      return
    }
    if (data.type === "error") return fail(String(data.text))
    if (data.type === "note" || data.type === "release") {
      const key = Number(data.key)
      if (!options.canPlay || !Number.isInteger(key) || key < 0 || key > 127) return
      const on = data.type === "note"
      if (on) keys.add(key)
      else if (!keys.delete(key)) return
      void host.note(key, on ? Math.min(1, Math.max(0, Number(data.velocity) || 0)) : 0, on)
      return
    }
    const index = controls.findIndex((c) => c.id === data.id)
    const control = controls[index]
    if (!control) return
    if (data.type === "begin") {
      gestures.set(index, values[index] ?? control.def)
      void host.edit(generation, index, values[index] ?? control.def, "begin")
    } else if (data.type === "end") {
      const value = gestures.get(index)
      if (value === undefined) return
      gestures.delete(index)
      void host.edit(generation, index, value, "end")
    } else if (data.type === "set" && gestures.has(index) && Number.isFinite(data.value)) {
      const value = Math.min(control.max, Math.max(control.min, data.value))
      gestures.set(index, value)
      values[index] = value
      turned?.(control.name)
      void host.edit(generation, index, value, "update")
    }
  })

  let values: number[] = []
  let turned: ((control: string) => void) | null = null
  let changed: ((now: Interface) => void) | null = null

  function show(next: Partial<Interface>, save = true) {
    const before = now
    now = { ...now, ...next }
    for (const tab of tabs) tab.setAttribute("aria-pressed", String(tab.dataset.view === now.view))
    document.body.dataset.view = now.view
    visual.value = now.visual
    canvas.hidden = now.visual === "off"
    shape.value = now.shape
    document.body.dataset.shape = now.shape
    const [width, height] = now.shape === "auto" ? [1, 1] : SHAPES[now.shape]
    document.body.style.setProperty("--ratio", String(width / height))
    if (save) void host.saveInterface(now)
    changed?.(now)
    if (before.ui !== now.ui || before.view !== now.view || !save) void openFrame()
  }
  for (const tab of tabs)
    tab.addEventListener("click", () => {
      if (isView(tab.dataset.view ?? "")) show({ view: tab.dataset.view as Interface["view"] })
    })
  visual.addEventListener("change", () => {
    if (isVisual(visual.value)) show({ visual: visual.value })
  })

  shape.addEventListener("change", () => {
    if (isShape(shape.value)) show({ shape: shape.value })
  })

  // --- the live view ---------------------------------------------------------------------------------------------

  let transport = { playing: false, tempo: 0 }
  const css = (name: string) => getComputedStyle(document.documentElement).getPropertyValue(name)

  function draw(wave: Float32Array, spectrum: Float32Array, sampleRate: number) {
    const scale = window.devicePixelRatio
    const [width, height] = [canvas.clientWidth * scale, canvas.clientHeight * scale]
    if (canvas.width !== width || canvas.height !== height) Object.assign(canvas, { width, height })
    const pen = canvas.getContext("2d")
    if (!pen || !width) return
    pen.clearRect(0, 0, width, height)
    pen.strokeStyle = css("--p-violet-400")
    pen.lineWidth = 1.5 * scale
    pen.beginPath()
    if (now.visual === "wave") {
      const shown = wave.length / 2
      let start = 0 // at a rising edge, so a steady tone stands still
      while (start < shown && !((wave[start] ?? 0) <= 0 && (wave[start + 1] ?? 0) > 0)) ++start
      if (start === shown) start = 0
      for (let i = 0; i < shown; ++i)
        pen.lineTo((i / (shown - 1)) * width, (0.5 - 0.47 * Math.min(1, Math.max(-1, wave[start + i] ?? 0))) * height)
    } else {
      const bin = sampleRate / 2 / spectrum.length
      const top = Math.log(20000 / 30)
      for (let x = 0; x < width; x += scale) {
        const from = (30 * Math.exp((x / width) * top)) / bin
        const to = Math.max(from + 1, (30 * Math.exp(((x + scale) / width) * top)) / bin)
        let db = -120
        for (let k = Math.floor(from); k < to && k < spectrum.length; ++k) db = Math.max(db, spectrum[k] ?? -120)
        pen.lineTo(x, Math.min(1, Math.max(0, -db / 90)) * height)
      }
    }
    pen.stroke()
  }

  async function live() {
    try {
      const custom = frame?.contentWindow
      if (!custom && (now.view === "custom" || now.visual === "off")) return
      const { samples, sampleRate } = await host.scope()
      const wave = new Float32Array(Uint8Array.from(atob(samples), (c) => c.charCodeAt(0)).buffer)
      const spectrum = spectrumOf(wave)
      if (custom) {
        const state: ToFrame = {
          values: Object.fromEntries(controls.map((c, i) => [c.id, values[i] ?? c.def])),
          ...transport,
          levels: options.levels(),
          wave,
          spectrum,
          sampleRate,
        }
        custom.postMessage(state, "*") // an opaque origin has no other name
      } else draw(wave, spectrum, sampleRate)
    } finally {
      setTimeout(live, 33)
    }
  }

  return {
    /** Saved with the project, or restored by the DAW. */
    restore(saved: Interface) {
      show(saved, false)
    },
    start: () => void live(),
    onChanged(listener: (now: Interface) => void) {
      changed = listener
    },
    /** The user edits the page. */
    write: (page: string) => show({ ui: page }),
    onTurned(listener: (control: string) => void) {
      turned = listener
    },
    /** Another patch runs: its page gets to know its controls. */
    patch(next: Control[], nextGeneration: number) {
      const same =
        JSON.stringify(next.map((c) => ({ ...c, slot: 0 }))) ===
        JSON.stringify(controls.map((c) => ({ ...c, slot: 0 })))
      if (!same) closeFrame()
      controls = next
      generation = nextGeneration
      if (!same || !frame) void openFrame()
    },
    news(state: Poll) {
      values = state.values.map((value, i) => gestures.get(i) ?? value)
      transport = state.song
    },
    /** The code was replaced by another patch: its page doesn't fit any more, but stays until there is a new one. */
    newPatch: () => show({ view: "generic" }),
    now: () => now,
    /** What a published plugin shows; nothing if the host's own sliders do. */
    page(): string {
      if (now.view === "custom") return now.ui
      return now.shape === "auto" ? "" : slidersPage(now.shape, now.visual)
    },
    errors: () => errors,
    async set(ui: string): Promise<string[]> {
      if (now.ui === ui && now.view === "custom") void openFrame()
      show({ ui, view: "custom" })
      await new Promise((resolve) => setTimeout(resolve, 800)) // what goes wrong at once is worth telling
      return errors
    },
    screenshot(what: string): Screenshot {
      const area = what === "window" ? document.body : get("interface")
      const { x, y, width, height } = area.getBoundingClientRect()
      const frame = window.frameElement?.getBoundingClientRect() // inside Plugin Circuit: where we are on its page
      return { x: x + (frame?.x ?? 0), y: y + (frame?.y ?? 0), width, height }
    },
  }
}

const frameScript = fetch("frame.js").then((response) => response.text())
