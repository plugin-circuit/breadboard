// The plugin side of the page (src/Editor_mac.mm binds `breadboardRequest`).
import type { Kind } from "./compile"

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
  { command: "get" } | { command: "context" } | { command: "set"; code: string; version: string }
export type AgentReply = { code?: string; version?: string; error?: string; warning?: string; user?: UserContext }
// What the user is doing. Seconds count back from now.
export type UserContext = {
  view: string // the open dialog, or the editor
  cursorLine: number
  selection?: { fromLine: number; toLine: number; text: string }
  typedSecondsAgo?: number
  turned?: { control: string; secondsAgo: number }
  shownError?: string
}
export type Hello = {
  helper: string
  home: Kind // the plugin the DAW inserted
  app: boolean // the app takes every kind
  firstTime: boolean // the window opens for the first time
  source: string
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
  texts: string[]
  controls?: Control[] // when `generation` changed
  agent?: AgentRequest // an AI agent wants the code, or to change it
  source?: string // when `revision` changed
  published?: Published // an export or upload is over
}
export type Phase = "begin" | "update" | "end"

declare global {
  interface Window {
    breadboardRequest(command: string, args: object): Promise<unknown>
  }
}

const request = <T>(command: string, args: object = {}) => window.breadboardRequest(command, args) as Promise<T>

export const host = {
  hello: () => request<Hello>("hello"),
  poll: (generation: number, revision: number) => request<Poll>("poll", { generation, revision }),
  draft: (source: string) => request<void>("draft", { source }),
  load: (source: string, name: string, module: string) => request<void>("load", { source, name, module }),
  edit: (generation: number, index: number, value: number, phase: Phase) =>
    request<void>("edit", { generation, index, value, phase }),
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
