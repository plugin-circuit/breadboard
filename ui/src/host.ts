// The plugin side of the page (src/Page.cpp binds `breadboardRequest`).
import type { Kind } from "./compile"
import type { Shape } from "./custom/sliders"

export type Control = {
  id: number
  name: string
  group: string
  min: number
  max: number
  def: number
  stepped: boolean
  slot: number // the DAW parameter it is on, -1 for none
}
export type AgentRequest =
  | { command: "set"; code: string; version: string }
  | { command: "get" }
  | { command: "context" }
  | { command: "getUi" }
  | { command: "setUi"; html: string; version: string }
  | { command: "screenshot"; area?: string }
export type AgentReply = {
  code?: string
  version?: string
  error?: string
  warning?: string
  user?: UserContext
  html?: string
  errors?: string[]
}
// What the user is doing. Seconds count back from now.
export type UserContext = {
  view: string // the open dialog, or the editor
  cursorLine: number
  selection?: { fromLine: number; toLine: number; text: string }
  typedSecondsAgo?: number
  turned?: { control: string; secondsAgo: number }
  shownError?: string
  interface: string // generic or custom
  interfaceErrors?: string[]
}
// How the patch looks (interface.ts)
export type Interface = {
  ui: string // the custom page's HTML
  view: "generic" | "custom"
  visual: "off" | "wave" | "spectrum" // the generic one's live view
  shape: Shape // the generic one's window
}
export type Screenshot = { x: number; y: number; width: number; height: number }
export type Hello = {
  helper: string
  home: Kind // the plugin the DAW inserted
  app: boolean // the app takes every kind
  embedded?: boolean // a view of Plugin Circuit, which has its own header and keyboard
  playing?: boolean // embedded: false while a plugin of the catalog is loaded
  firstTime: boolean // the window opens for the first time
  source: string
  interface: Interface
  compiled: string
  revision: number
  version: string
  api: string // Plugin Circuit's address
  publisher: { author?: string; user?: string }
}
export type Published = { error: string; path?: string; url?: string }
export type Poll = {
  generation: number
  revision: number
  loading: boolean
  error: string
  name: string
  peak: [number, number]
  values: number[]
  song: { playing: boolean; tempo: number }
  texts: string[]
  controls?: Control[] // when `generation` changed
  agent?: AgentRequest // an AI agent wants the code, or to change it
  source?: string // when `revision` changed
  interface?: Interface // likewise
  published?: Published // an export or upload is over
}
export type Phase = "begin" | "update" | "end"

declare global {
  interface Window {
    breadboardRequest(command: string, args: object, token: string): Promise<unknown>
  }
}

// Only this page gets the token: a custom interface's frame could reach the native side, but isn't answered without it
const tokenElement = document.querySelector<HTMLMetaElement>('meta[name="token"]')
const token = tokenElement?.content ?? ""
tokenElement?.remove()

// inside Plugin Circuit this page is a frame of its page, which has the connection
const native = window.parent
const request = <T>(command: string, args: object = {}) => native.breadboardRequest(command, args, token) as Promise<T>

export const host = {
  hello: () => request<Hello>("hello"),
  poll: (generation: number, revision: number) => request<Poll>("poll", { generation, revision }),
  draft: (source: string) => request<void>("draft", { source }),
  load: (source: string, name: string, module: string) => request<void>("load", { source, name, module }),
  edit: (generation: number, index: number, value: number, phase: Phase) =>
    request<void>("edit", { generation, index, value, phase }),
  saveInterface: (now: Interface) => request<void>("interface", now),
  scope: () => request<{ samples: string; sampleRate: number }>("scope"),
  screenshot: (area: Screenshot) => request<void>("screenshot", area),
  agentReply: (reply: AgentReply) => request<void>("agentReply", reply),
  publish: (
    how: "export" | "upload",
    what: { author: string; user: string; bundle: string; fileName: string; meta: string },
  ) => request<void>(how, what),
  openPublished: () => request<void>("openPublished"),
  note: (key: number, velocity: number, on: boolean) => request<void>("note", { key, velocity, on }),
}

export function base64(bytes: Uint8Array): string {
  let text = ""
  for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000))
  return btoa(text)
}
