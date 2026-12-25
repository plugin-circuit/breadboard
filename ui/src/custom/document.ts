// SPDX-License-Identifier: MIT-0
// Puts our script in front of a custom page. The page is one HTML document and may load nothing from outside itself.
const POLICY =
  "default-src 'none'; script-src 'unsafe-inline' blob:; style-src 'unsafe-inline'; img-src data: blob:; font-src data:; " +
  "media-src data: blob:; base-uri 'none'; form-action 'none'"

export function customDocument(page: string, script: string, constants: Record<string, unknown>): string {
  const given = Object.entries(constants).map(
    ([name, value]) => `const ${name} = ${JSON.stringify(value).replaceAll("<", "\\u003c")};`,
  )
  // the parser drops the page's own <!doctype>, <html> and <head> tags that follow, and keeps what is in them
  return `<!doctype html><html><head><meta charset="utf-8"><meta http-equiv="Content-Security-Policy" content="${POLICY}"><script>{${given.join("")}${script.replaceAll("</script", "<\\/script")}}</script>${page}`
}

/** The window a published plugin opens with: `<meta name="plugin-size" content="640x400">`. */
export function sizeOf(page: string): { width: number; height: number } {
  const [, width, height] = /<meta\s+name="plugin-size"\s+content="(\d+)x(\d+)"/i.exec(page) ?? []
  const within = (text: string | undefined, usual: number) => Math.min(2000, Math.max(200, Number(text) || usual))
  return { width: within(width, 640), height: within(height, 400) }
}

export type PageScript = { attributes: string; code: string }

/** For the frame in Breadboard: WebKit reports errors of an isolated frame's inline scripts as "Script error." only, but
 *  not those of scripts from a blob: address the frame made. So each inline script becomes a call of `runScript`
 *  (frame.ts), which loads it that way in its place. Its lines keep their numbers in the page. */
export function withScriptsApart(page: string): { page: string; scripts: PageScript[] } {
  const scripts: PageScript[] = []
  const apart = page.replace(
    /<script\b((?:"[^"]*"|'[^']*'|[^>"'])*)>([\s\S]*?)<\/script\s*>/gi,
    (whole: string, attributes: string, code: string, at: number) => {
      const type = /\btype\s*=\s*["']?([^"'\s>]*)/i.exec(attributes)?.[1]?.toLowerCase() ?? ""
      if (/\bsrc\s*=/i.test(attributes) || !["", "text/javascript", "module"].includes(type)) return whole
      const before = page.slice(0, at + whole.indexOf(">") + 1).split("\n").length - 1
      scripts.push({ attributes, code: "\n".repeat(before) + code })
      return `<script>runScript(${scripts.length - 1})</script>`
    },
  )
  return { page: apart, scripts }
}
