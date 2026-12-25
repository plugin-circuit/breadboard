// Windows: runs the window test's scripts in the plugin's page, over the debugging port of its webview. Prints a free
// port first; then answers each line {"code": "..."} or {"picture": "file.png"} with a JSON string.
type Json = { [key: string]: any }
const probe = Bun.serve({ port: 0, hostname: "127.0.0.1", fetch: () => new Response() })
const port = probe.port
await probe.stop(true)
console.log(port)

let open: { url: string; socket: WebSocket } | undefined
let id = 0
const waiting = new Map<number, (reply: Json) => void>()

async function page(): Promise<WebSocket> {
  const targets = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()) as Json[]
  const url = targets.find((t) => t.type === "page" && t.url.startsWith("https://choc.localhost"))?.webSocketDebuggerUrl
  if (!url) throw new Error("no page")
  if (open?.url === url && open.socket.readyState === WebSocket.OPEN) return open.socket
  const socket = new WebSocket(url)
  socket.onmessage = ({ data }) => {
    const reply = JSON.parse(String(data))
    waiting.get(reply.id)?.(reply)
    waiting.delete(reply.id)
  }
  await new Promise((resolve, reject) => {
    socket.onopen = resolve
    socket.onerror = () => reject(new Error("can't connect"))
  })
  open = { url, socket }
  return socket
}
async function send(method: string, params: Json): Promise<Json> {
  const socket = await page()
  const own = ++id
  return new Promise((resolve, reject) => {
    waiting.set(own, resolve)
    setTimeout(() => reject(new Error("timed out")), 5000)
    socket.send(JSON.stringify({ id: own, method, params }))
  })
}
async function answer(request: Json): Promise<string> {
  if (request.picture) {
    const { result } = await send("Page.captureScreenshot", { format: "png" })
    await Bun.write(request.picture, Buffer.from(result.data, "base64"))
    return ""
  }
  const { result, error } = await send("Runtime.evaluate", { expression: request.code, returnByValue: true, userGesture: true })
  if (error) return `JS error: ${error.message}`
  if (result.exceptionDetails) return `JS error: ${result.exceptionDetails.exception?.description ?? result.exceptionDetails.text}`
  const { value } = result.result
  return typeof value === "boolean" ? String(Number(value)) : value === undefined || value === null ? "" : String(value)
}
for await (const line of console) {
  let text: string
  try {
    text = await answer(JSON.parse(line))
  } catch (e) {
    text = `JS ${e instanceof Error ? e.message : e}`
  }
  console.log(JSON.stringify(text))
}
process.exit(0)
