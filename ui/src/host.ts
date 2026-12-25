// The plugin side of the page (src/Editor_mac.mm binds `breadboardRequest`).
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
export type Hello = { instrument: boolean; source: string; compiled: string; revision: number; version: string }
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
  source?: string // when `revision` changed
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
  note: (key: number, velocity: number, on: boolean) => request<void>("note", { key, velocity, on }),
}

export function base64(bytes: Uint8Array): string {
  let text = ""
  for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000))
  return btoa(text)
}
