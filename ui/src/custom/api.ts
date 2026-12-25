// SPDX-License-Identifier: MIT-0
// `plugin`, the object a custom interface talks to. The same in Breadboard (frame.ts) and in a published plugin
// (published.ts), so a page works in both unchanged. Described for agents in mcp/main.cpp, kUiGuide.
export type Param = {
  id: number
  name: string
  group: string
  min: number
  max: number
  default: number
  stepped: boolean
}
export type State = {
  values: Record<number, number> // by param id
  playing: boolean
  tempo: number
  // the sound that comes out; null where the page can't know it (a published plugin, so far)
  levels: [number, number] | null // peaks, 1 is full scale
  wave: Float32Array | null // the newest samples, mono
  spectrum: Float32Array | null // dB from 0 Hz to half the sample rate, evenly spaced
  sampleRate: number
}
export type Ref = string | number // a param's name, or its id
export type Send = {
  begin(id: number): void
  set(id: number, value: number): void
  end(id: number): void
  note(key: number, velocity: number): void
  release(key: number): void
}

export function makeApi(params: Param[], send: Send) {
  const state: State = {
    values: Object.fromEntries(params.map((p) => [p.id, p.default])),
    playing: false,
    tempo: 0,
    levels: null,
    wave: null,
    spectrum: null,
    sampleRate: 48000,
  }
  const listeners = new Set<(state: State) => void>()
  const held = new Set<number>() // params in a gesture
  const setAt = new Map<number, number>() // when the page set a param last
  const find = (ref: Ref) => {
    const found = params.find((p) => p.id === ref) ?? params.find((p) => p.name === ref)
    if (!found) throw new Error(`There is no control "${ref}". There are: ${params.map((p) => p.name).join(", ")}`)
    return found
  }
  const api = {
    params,
    state,
    value: (ref: Ref) => state.values[find(ref).id] ?? 0,
    begin(ref: Ref) {
      const { id } = find(ref)
      if (held.has(id)) return
      held.add(id)
      send.begin(id)
    },
    set(ref: Ref, value: number) {
      const { id, min, max, stepped } = find(ref)
      if (!Number.isFinite(value)) throw new Error(`"${ref}" can't be set to ${value}`)
      const inside = Math.min(max, Math.max(min, stepped ? Math.round(value) : value))
      state.values[id] = inside
      setAt.set(id, performance.now())
      const alone = !held.has(id)
      if (alone) send.begin(id)
      send.set(id, inside)
      if (alone) send.end(id)
    },
    end(ref: Ref) {
      const { id } = find(ref)
      if (held.delete(id)) send.end(id)
    },
    note: (key: number, velocity = 0.8) => send.note(key, velocity),
    release: (key: number) => send.release(key),
    onState(listener: (state: State) => void) {
      listeners.add(listener)
      listener(state)
      return () => listeners.delete(listener)
    },
  }
  const update = (news: Partial<State>) => {
    const values = { ...state.values, ...news.values }
    // under the user's hand: theirs, and for a moment after, while older values may still be on their way
    const recent = [...setAt].filter(([, at]) => performance.now() - at < 1000).map(([id]) => id)
    for (const id of [...held, ...recent]) values[id] = state.values[id] ?? 0
    Object.assign(state, news, { values })
    for (const listener of listeners) listener(state)
  }
  return { api: Object.freeze(api), update }
}
