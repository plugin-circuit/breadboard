// SPDX-License-Identifier: MIT-0
// Runs inside a published plugin's page, before its own code: `plugin` over the messages of the Faust adapter.
import { type PluginDescription, PluginGui } from "@faustwave/faustwasm-webclap/gui"
import { makeApi } from "./api"
import { spectrumOf } from "./spectrum"

declare const BREADBOARD_DESCRIPTION: PluginDescription

const gui = new PluginGui(BREADBOARD_DESCRIPTION, (message) => window.parent.postMessage(message.buffer, "*"))
const params = BREADBOARD_DESCRIPTION.params
  .filter((p) => !p.hidden)
  .map((p) => ({
    id: p.id,
    name: p.label,
    group: p.group,
    min: p.min,
    max: p.max,
    default: p.init,
    stepped: p.type === "button" || p.type === "checkbox" || p.step === 1,
  }))
const { api, update } = makeApi(params, {
  begin: (id) => gui.begin(id),
  set: (id, value) => gui.set(id, value),
  end: (id) => gui.end(id),
  note: (key, velocity) => gui.note(key, velocity),
  release: (key) => gui.release(key),
})
Object.defineProperty(window, "plugin", { value: api })
gui.onState(({ values, playing, tempo }) => update({ values: Object.fromEntries(values), playing, tempo }))
gui.onSound(({ levels, wave, sampleRate }) => {
  if (wave.length) update({ levels, wave, spectrum: spectrumOf(wave), sampleRate }) // none: a MIDI effect
})
