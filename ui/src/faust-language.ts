// Faust in the editor, and the colours of both editors.
import { HighlightStyle, StreamLanguage, syntaxHighlighting } from "@codemirror/language"
import { tags } from "@lezer/highlight"

const words = (list: string) => new Set(list.split(" "))
const keywords = words(
  "import component library environment declare with letrec where case seq par sum prod process effect",
)
const builtins = words(
  "hslider vslider nentry button checkbox hbargraph vbargraph hgroup vgroup tgroup attach mem prefix int float rdtable " +
    "rwtable select2 select3 ffunction fconstant fvariable waveform soundfile route inputs outputs ondemand abs acos asin atan " +
    "atan2 ceil cos exp floor fmod log log10 max min pow remainder rint sin sqrt tan",
)

const language = StreamLanguage.define<{ comment: boolean }>({
  name: "faust",
  startState: () => ({ comment: false }),
  token(stream, state) {
    if (state.comment || stream.match("/*")) {
      state.comment = !stream.match(/^.*?\*\//)
      if (state.comment) stream.skipToEnd()
      return "comment"
    }
    if (stream.eatSpace()) return null
    if (stream.match(/^\/\/.*/)) return "comment"
    if (stream.match(/^"[^"]*"?/)) return "string"
    if (stream.match(/^(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?f?/)) return "number"
    if (stream.match(/^(<:|:>|\\|->|=>|[:~,!_+\-*/%^&|<>='@])/)) return "operator"
    const word = stream.match(/^[A-Za-z][A-Za-z0-9_]*/) as RegExpMatchArray | null
    if (word) {
      if (keywords.has(word[0])) return "keyword"
      if (builtins.has(word[0])) return "atom"
      return stream.peek() === "." ? "namespace" : "variableName"
    }
    stream.next()
    return null
  },
  languageData: { commentTokens: { line: "//", block: { open: "/*", close: "*/" } } },
})

export const colours = HighlightStyle.define([
  { tag: tags.comment, color: "var(--c-text-faint)", fontStyle: "italic" },
  { tag: tags.string, color: "var(--p-teal-300)" },
  { tag: tags.number, color: "var(--p-rose-300)" },
  { tag: tags.operator, color: "var(--p-indigo-300)" },
  { tag: tags.keyword, color: "var(--p-violet-300)", fontWeight: "600" },
  { tag: tags.atom, color: "var(--p-violet-400)" },
  { tag: tags.namespace, color: "var(--p-indigo-400)" },
  // the graphics' HTML, CSS and JavaScript
  { tag: [tags.tagName, tags.propertyName], color: "var(--p-indigo-300)" },
  { tag: [tags.attributeName, tags.className, tags.labelName], color: "var(--p-violet-400)" },
  { tag: [tags.unit, tags.bool, tags.null, tags.color], color: "var(--p-rose-300)" },
  { tag: [tags.documentMeta, tags.angleBracket], color: "var(--c-text-faint)" },
])

export const faust = [language, syntaxHighlighting(colours)]
