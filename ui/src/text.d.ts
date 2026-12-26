declare module "*.html" {
  const page: string
  export default page
}
declare module "*.dsp" {
  const source: string
  export default source
}
declare module "@grame/faustwasm/dist/esm/index.js" {
  export * from "@grame/faustwasm"
}
