// SPDX-License-Identifier: MIT-0
// The spectrum of the newest samples in dB; a full-scale sine reads 0. Length: half the samples'.
export function spectrumOf(wave: Float32Array): Float32Array {
  const n = wave.length // a power of two
  const re = new Float64Array(n)
  const im = new Float64Array(n)
  const at = (list: ArrayLike<number>, i: number) => list[i] as number
  for (let i = 0, j = 0; i < n; ++i) {
    re[j] = at(wave, i) * (0.5 - 0.5 * Math.cos((2 * Math.PI * i) / n))
    let bit = n >> 1
    for (; j & bit; bit >>= 1) j ^= bit
    j ^= bit
  }
  for (let size = 2; size <= n; size *= 2) {
    const half = size / 2
    for (let k = 0; k < half; ++k) {
      const c = Math.cos((-2 * Math.PI * k) / size)
      const s = Math.sin((-2 * Math.PI * k) / size)
      for (let a = k; a < n; a += size) {
        const b = a + half
        const x = at(re, b) * c - at(im, b) * s
        const y = at(re, b) * s + at(im, b) * c
        re[b] = at(re, a) - x
        im[b] = at(im, a) - y
        re[a] = at(re, a) + x
        im[a] = at(im, a) + y
      }
    }
  }
  return Float32Array.from({ length: n / 2 }, (_, i) =>
    Math.max(-120, 20 * Math.log10((Math.hypot(at(re, i), at(im, i)) * 4) / n + 1e-9)),
  )
}
