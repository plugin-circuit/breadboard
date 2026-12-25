// Stands in for the website's POST /v1/uploads (its docs/API.md). Prints its port; run by breadboard-editor-test.
const server = Bun.serve({
  port: 0,
  hostname: "127.0.0.1",
  async fetch(request) {
    const refuse = (status: number, error: string) => Response.json({ error }, { status })
    if (request.method !== "POST" || new URL(request.url).pathname !== "/v1/uploads") return refuse(404, "not found")
    const user = request.headers.get("X-PluginCircuit-User")
    const form = await request.formData()
    const file = form.get("bundle")
    if (!(file instanceof File)) return refuse(400, "missing file field 'bundle'")
    const meta = JSON.parse(String(form.get("meta")))
    const [plugin] = meta.plugins
    if (user === "someone") return refuse(409, `plugin id ${plugin.id} is already published by another`)
    const files = await new Bun.Archive(await file.bytes()).files()
    const module = Buffer.from((await files.get("module.wasm")?.bytes()) ?? [])
    if (!module.includes(plugin.id) || !module.includes(plugin.name)) return refuse(400, "the module isn't this plugin")
    if (!files.has("LICENSE") || !plugin.features.length || !meta.description) return refuse(400, "incomplete")
    return Response.json({ plugins: [{ id: plugin.id }] }, { status: 201 })
  },
})
console.log(server.port)
for await (const _ of Bun.stdin.stream()); // ends with the test, however that ends
process.exit(0)
