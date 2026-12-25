// SPDX-License-Identifier: MIT-0
// Runs inside the custom interface's frame, before its own code (../interface.ts puts it there).
import { makeApi, type Param, type State } from "./api"
import type { PageScript } from "./document"

export type ToFrame = Partial<State>
export type FromFrame =
  | { type: "begin" | "end"; id: number }
  | { type: "set"; id: number; value: number }
  | { type: "note"; key: number; velocity: number }
  | { type: "release"; key: number }
  | { type: "error"; text: string }
  | { type: "here" }

declare const BREADBOARD_PARAMS: Param[]
declare const BREADBOARD_SCRIPTS: PageScript[]

const tell = (message: FromFrame) => window.parent.postMessage(message, "*")
const { api, update } = makeApi(BREADBOARD_PARAMS, {
  begin: (id) => tell({ type: "begin", id }),
  set: (id, value) => tell({ type: "set", id, value }),
  end: (id) => tell({ type: "end", id }),
  note: (key, velocity) => tell({ type: "note", key, velocity }),
  release: (key) => tell({ type: "release", key }),
})
Object.defineProperty(window, "plugin", { value: api })

Object.defineProperty(window, "runScript", {
  value: (index: number) => {
    const script = BREADBOARD_SCRIPTS[index]
    if (!script) return
    const address = URL.createObjectURL(new Blob([script.code], { type: "text/javascript" }))
    document.write(`<script${script.attributes} src="${address}"></script>`) // the parser waits for it, as for the original
  },
})

const report = (text: string) => tell({ type: "error", text })
// the page's own line, also when the error comes from our code that it called
const lineOf = (error: unknown) =>
  error instanceof Error ? /blob:[^\n]*?:(\d+):\d+/.exec(error.stack ?? "")?.[1] : undefined
window.addEventListener("error", ({ error, message, lineno }) => report(`${message} (line ${lineOf(error) ?? lineno})`))
window.addEventListener("unhandledrejection", ({ reason }) => {
  const line = lineOf(reason)
  report(String(reason) + (line ? ` (line ${line})` : ""))
})
document.addEventListener("securitypolicyviolation", (event) =>
  report(`Blocked: ${event.blockedURI || event.violatedDirective}. The page can't load anything from outside itself`),
)
window.addEventListener("message", (event: MessageEvent<ToFrame | "there?">) => {
  if (event.source !== window.parent) return
  if (event.data === "there?") tell({ type: "here" })
  else update(event.data)
})
