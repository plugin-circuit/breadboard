// SPDX-License-Identifier: MIT-0
// The sliders as a page of the published plugin, in the shape the user chose.
import page from "./sliders.html" with { type: "text" }

/** The window a published plugin opens with. "auto" has no page: the host shows sliders of its own. */
export const SHAPES = { square: [480, 480], classic: [640, 480], wide: [800, 400], tall: [400, 600] } as const
export type Shape = "auto" | keyof typeof SHAPES
export const isShape = (text: string): text is Shape => text === "auto" || text in SHAPES

export function slidersPage(shape: keyof typeof SHAPES, visual: "off" | "wave" | "spectrum"): string {
  return page.replace("SIZE", SHAPES[shape].join("x")).replace("VIEW", visual)
}
