// "Publish": saves the patch as a WCLAP file, or uploads it to Plugin Circuit. What the dialog asks is written into the
// code as Faust's own `declare` lines, so the code stays the one place that describes the plugin.
import type { Bundle } from "./compile"
import { base64, type Hello, host, type Published } from "./host"

const KEYS = ["name", "author", "version", "description", "license"] as const
type Key = (typeof KEYS)[number]

const lineOf = (key: Key) => new RegExp(`^[ \\t]*declare[ \\t]+${key}[ \\t]+"([^"\\n]*)"[ \\t]*;`, "m")
export const declared = (source: string, key: Key) => lineOf(key).exec(source)?.[1] ?? ""

export function withDeclared(source: string, values: Record<Key, string>): string {
  let text = source
  let previous = ""
  for (const key of KEYS) {
    const value = values[key].replace(/["\\\n]/g, "").trim()
    const line = `declare ${key} "${value}";`
    if (lineOf(key).test(text)) text = text.replace(lineOf(key), () => line)
    else if (value && previous) text = text.replace(previous, () => `${previous}\n${line}`)
    else if (value) text = `${line}\n${text}`
    else continue
    previous = line
  }
  return text
}

const slug = (text: string) =>
  text
    .normalize("NFKD")
    .replace(/\p{M}/gu, "")
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-+|-+$/g, "")

type Page = {
  source: () => string
  setSource: (text: string) => void
  licences: () => string[]
  hasPage: () => boolean
  bundle: (source: string, id: string) => Promise<Bundle>
  hash: (text: string) => string
}

export function setUpPublishing(hello: Hello, page: Page): (published: Published) => void {
  const find = <T extends HTMLElement>(selector: string) => dialog.querySelector<T>(selector) as T
  const dialog = document.getElementById("publish") as HTMLDialogElement
  const field = (name: string) => find<HTMLInputElement>(`[name="${name}"]`)
  const message = find("#publish-message")
  const link = find<HTMLButtonElement>("#publish-open")
  const buttons = [...dialog.querySelectorAll<HTMLButtonElement>("[data-publish]")]
  field("author").value = hello.publisher.author ?? ""
  field("user").value = hello.publisher.user ?? ""
  find("#publish-api").textContent = hello.api

  const say = (text: string, kind: "" | "ok" | "error" = "") => {
    message.textContent = text
    message.dataset.kind = kind
  }
  const busy = (on: boolean) => {
    for (const button of buttons) button.disabled = on
  }

  document.getElementById("publish-button")?.addEventListener("click", () => {
    for (const key of KEYS) {
      const value = declared(page.source(), key)
      if (value) field(key).value = value
      else if (key !== "author") field(key).value = key === "version" ? "1.0.0" : ""
    }
    const licences = page.licences()
    find("#publish-licences").hidden = !licences.length
    find("#publish-licences").textContent =
      `Check these licences first, they may set terms for your plugin: ${licences.join(", ")}`
    find("#publish-page").hidden = !page.hasPage()
    field("rights").checked = false
    link.hidden = true
    say("")
    dialog.showModal()
  })

  const publish = async (upload: boolean) => {
    const value = (name: string) => field(name).value.trim()
    const user = value("user").toLowerCase()
    const missing = (["name", "author", "version"] as const).find((key) => !value(key))
    if (missing) return say(`Fill in the ${missing}`, "error")
    if (upload && !/^[a-z0-9][a-z0-9_.-]{1,23}$/.test(user))
      return say("The username takes 2 to 24 letters, digits, dots, dashes or underscores", "error")
    if (upload && !field("rights").checked) return say("Confirm that you may publish this", "error")

    busy(true)
    link.hidden = true
    say("Building the plugin…")
    try {
      const values = Object.fromEntries(KEYS.map((key) => [key, value(key)])) as Record<Key, string>
      const text = withDeclared(page.source(), values)
      if (text !== page.source()) page.setSource(text)
      const part = (name: string) => slug(name) || page.hash(name)
      const { bundle, plugin } = await page.bundle(text, `breadboard.${part(values.author)}.${part(values.name)}`)
      say(upload ? "Uploading…" : "Choose where to save it…")
      const meta = { plugins: [plugin], description: values.description, license: values.license }
      await host.publish(upload ? "upload" : "export", {
        author: values.author,
        user,
        bundle: base64(bundle),
        fileName: `${plugin.name.replace(/[/:\\*?"<>|]+/g, "-")}.wclap.tar.gz`,
        meta: JSON.stringify(meta),
      })
    } catch (e) {
      busy(false)
      say(e instanceof Error ? e.message : String(e), "error")
    }
  }
  for (const button of buttons)
    button.addEventListener("click", () => void publish(button.dataset.publish === "upload"))
  link.addEventListener("click", () => void host.openPublished())

  return ({ error, path, url }) => {
    busy(false)
    link.hidden = !url
    if (error) say(error, "error")
    else if (url) say("It's in the catalog", "ok")
    else say(path ? `Saved to ${path}` : "", "ok")
  }
}
