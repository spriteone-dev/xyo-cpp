import {
  allLanguages,
  Block,
  Comment,
  Document,
  documentFromJsonObject,
  Glow,
  Icon,
  Input,
  Label,
  registerLanguageInRegistry,
  Script,
  type ASTNode,
  type BlockInfo,
  type LanguageData,
} from './model.ts'
import { getWasmSync, initWasm, isWasmReady, type XyoRenderBridge } from './wasm.ts'
import { blockPath, translatePath, type BlockKind } from './geometry.ts'

export {
  allLanguages,
  Block,
  Comment,
  Document,
  Glow,
  Icon,
  Input,
  Label,
  Script,
  blockPath,
  translatePath,
  initWasm,
  isWasmReady,
  type ASTNode,
  type BlockInfo,
  type BlockKind,
  type LanguageData,
}

export type RenderStyle =
  | 'scratch3'
  | 'scratch3-high-contrast'
  | 'scratch2'
  | 'xyo'
  | 'astro'
  | string

export interface ParseOptions {
  inline?: boolean
  languages?: string[]
  dialect?: string
}

export interface RenderOptions extends ParseOptions {
  style?: RenderStyle
  scale?: number
  includeStyle?: boolean
}

export interface RenderMatchingOptions extends RenderOptions {
  read?: (el: Element, options: RenderMatchingOptions) => string
  parse?: (code: string, options: ParseOptions) => Document
  render?: (doc: Document, options: RenderOptions) => SVGSVGElement
  replace?: (el: Element, svg: SVGSVGElement, doc: Document, options: RenderMatchingOptions) => void
}

export interface RenderedSVG {
  svg: string
  width: number
  height: number
}

const pendingLanguages: Record<string, LanguageData> = {}

/**
 * Initialize the C++/WASM rendering engine and flush any pre-registered languages.
 */
export async function init(moduleOptions?: Record<string, unknown>): Promise<XyoRenderBridge> {
  const bridge = await initWasm(moduleOptions)
  for (const [code, lang] of Object.entries(pendingLanguages)) {
    const ok = bridge.loadLanguage(code, JSON.stringify(lang))
    if (!ok) {
      throw new Error(`Failed to load language '${code}': ${bridge.lastError()}`)
    }
    delete pendingLanguages[code]
  }
  return bridge
}

/**
 * scratchblocks-compatible loadLanguages({ ja, de, ... }).
 * Works both before and after init().
 */
export function loadLanguages(languages: Record<string, LanguageData>): void {
  for (const [code, data] of Object.entries(languages)) {
    registerLanguageInRegistry(code, data)
    if (isWasmReady()) {
      const bridge = getWasmSync()
      const ok = bridge.loadLanguage(code, JSON.stringify(data))
      if (!ok) {
        throw new Error(`Failed to load language '${code}': ${bridge.lastError()}`)
      }
    } else {
      pendingLanguages[code] = data
    }
  }
}

/**
 * scratchblocks-compatible parse(code, options).
 */
export function parse(code: string, options: ParseOptions = {}): Document {
  if (options.dialect) {
    throw new Error("Option 'dialect' no longer supported")
  }
  const languages = options.languages ?? ['en']
  for (const lc of languages) {
    if (!allLanguages[lc]) {
      throw new Error(`Unknown language: '${lc}'`)
    }
  }
  const bridge = getWasmSync()
  const jsonStr = bridge.parseJson(code, languages.join(','), options.inline ? 1 : 0)
  return documentFromJsonObject(JSON.parse(jsonStr))
}

/**
 * scratchblocks-compatible stringify(doc).
 */
export function stringify(doc: Document | ASTNode): string {
  return doc.stringify()
}

/**
 * Construct a Document from a serialized JSON object or JSON string.
 */
export function fromJSON(json: string | Record<string, unknown>): Document {
  const obj = typeof json === 'string' ? JSON.parse(json) : json
  return documentFromJsonObject(obj)
}

/**
 * Render scratchblocks code or Document directly to an SVG XML string (ideal for SSR / Astro / Node).
 */
export function renderSVGString(
  codeOrDoc: string | Document,
  options: RenderOptions = {},
): RenderedSVG {
  const bridge = getWasmSync()
  const style = options.style ?? 'scratch3'
  const scale = options.scale || 1
  const includeStyle = options.includeStyle ?? true
  validateStyle(style)

  let svg: string
  if (typeof codeOrDoc === 'string') {
    const languages = options.languages ?? ['en']
    for (const lc of languages) {
      if (!allLanguages[lc]) {
        throw new Error(`Unknown language: '${lc}'`)
      }
    }
    svg = bridge.renderSvg(
      codeOrDoc,
      style,
      languages.join(','),
      scale,
      options.inline ? 1 : 0,
      includeStyle ? 1 : 0,
    )
  } else {
    svg = bridge.renderDocJsonSvg(
      JSON.stringify(codeOrDoc.toJSON()),
      style,
      scale,
      includeStyle ? 1 : 0,
    )
  }
  return {
    svg,
    width: bridge.lastWidth(),
    height: bridge.lastHeight(),
  }
}

function validateStyle(style: string): void {
  if (
    style === 'scratch2' ||
    style === 'xyo' ||
    style === 'astro' ||
    /^scratch3($|-)/.test(style)
  ) {
    return
  }
  throw new Error(`Unknown style: ${style}`)
}

/**
 * scratchblocks-compatible DocumentView.
 */
export class DocumentView {
  doc: Document
  style: string
  scale: number
  width = 0
  height = 0
  el: SVGSVGElement | null = null
  private lastSvgXml: string | null = null

  constructor(doc: Document, options: RenderOptions = {}) {
    this.doc = doc
    this.style = options.style ?? 'scratch2'
    validateStyle(this.style)
    this.scale = options.scale || 1
  }

  render(cb?: unknown): SVGSVGElement {
    if (typeof cb === 'function') {
      throw new Error('render() no longer takes a callback')
    }
    const res = renderSVGString(this.doc, {
      style: this.style,
      scale: this.scale,
      includeStyle: false,
    })
    this.width = res.width
    this.height = res.height
    this.lastSvgXml = res.svg

    if (typeof DOMParser === 'undefined') {
      throw new Error(
        'DOMParser is unavailable in this environment; use renderSVGString() or exportSVGString() instead.',
      )
    }
    const parsed = new DOMParser().parseFromString(res.svg, 'image/svg+xml')
    const svgEl = parsed.documentElement as unknown as SVGSVGElement
    if (typeof document !== 'undefined' && typeof document.importNode === 'function') {
      this.el = document.importNode(svgEl, true)
    } else {
      this.el = svgEl
    }
    return this.el
  }

  exportSVGString(): string {
    const res = renderSVGString(this.doc, {
      style: this.style,
      scale: this.scale,
      includeStyle: true,
    })
    this.width = res.width
    this.height = res.height
    this.lastSvgXml = res.svg
    return res.svg
  }

  exportSVG(): string {
    const xml = this.exportSVGString()
    return `data:image/svg+xml;utf8,${xml.replace(/[#]/g, encodeURIComponent)}`
  }

  toCanvas(cb: (canvas: HTMLCanvasElement) => void, exportScale = 1.0): void {
    const xml = this.exportSVG()
    const canvas = document.createElement('canvas')
    canvas.width = Math.max(1, this.width * exportScale * this.scale)
    canvas.height = Math.max(1, this.height * exportScale * this.scale)
    const context = canvas.getContext('2d')!
    const image = new Image()
    image.src = xml
    image.onload = () => {
      context.save()
      context.scale(exportScale, exportScale)
      context.drawImage(image, 0, 0)
      context.restore()
      cb(canvas)
    }
  }

  exportPNG(cb: (url: string) => void, scale = 1.0): void {
    this.toCanvas((canvas) => {
      if (
        typeof URL !== 'undefined' &&
        URL.createObjectURL &&
        typeof Blob !== 'undefined' &&
        canvas.toBlob
      ) {
        canvas.toBlob((blob) => {
          cb(blob ? URL.createObjectURL(blob) : canvas.toDataURL('image/png'))
        }, 'image/png')
      } else {
        cb(canvas.toDataURL('image/png'))
      }
    }, scale)
  }
}

export function newView(doc: Document, options: RenderOptions = {}): DocumentView {
  return new DocumentView(doc, { style: 'scratch2', ...options })
}

export function render(doc: Document, options: RenderOptions = {}): SVGSVGElement {
  if (typeof options === 'function') {
    throw new Error('render() no longer takes a callback')
  }
  const style = options.style ?? 'scratch2'
  const view = newView(doc, { ...options, style })
  const svg = view.render()
  svg.classList.add(`scratchblocks-style-${style}`)
  return svg
}

export function read(el: Element, options: RenderMatchingOptions = {}): string {
  const html = el.innerHTML.replace(/<br>\s?|\n|\r\n|\r/gi, '\n')
  const pre = document.createElement('pre')
  pre.innerHTML = html
  let code = pre.textContent ?? ''
  if (options.inline) {
    code = code.replace('\n', '')
  }
  return code
}

export function replace(
  el: Element,
  svg: SVGSVGElement,
  doc: Document,
  options: RenderMatchingOptions = {},
): void {
  let container: HTMLElement
  if (options.inline) {
    container = document.createElement('span')
    let cls = 'scratchblocks scratchblocks-inline'
    if (doc.scripts[0] && !doc.scripts[0].isEmpty) {
      const first = doc.scripts[0].blocks[0]
      if (first instanceof Block) {
        cls += ` scratchblocks-inline-${first.info.shape}`
      }
    }
    container.className = cls
    container.style.display = 'inline-block'
    container.style.verticalAlign = 'middle'
  } else {
    container = document.createElement('div')
    container.className = 'scratchblocks'
  }
  container.appendChild(svg)
  el.innerHTML = ''
  el.appendChild(container)
}

export function renderMatching(selector = 'pre.blocks', options: RenderMatchingOptions = {}): void {
  const opts: Required<
    Pick<
      RenderMatchingOptions,
      'style' | 'inline' | 'languages' | 'scale' | 'read' | 'parse' | 'render' | 'replace'
    >
  > = {
    style: 'scratch2',
    inline: false,
    languages: ['en'],
    scale: 1,
    read,
    parse,
    render,
    replace,
    ...options,
  }

  const results = Array.from(document.querySelectorAll(selector))
  for (const el of results) {
    const code = opts.read(el, opts)
    const doc = opts.parse(code, opts)
    const svg = opts.render(doc, opts)
    opts.replace(el, svg, doc, opts)
  }
}

export function getStyleCss(style: RenderStyle = 'scratch3'): string {
  return getWasmSync().styleCss(style)
}

export function appendStyles(targetDoc: globalThis.Document = document): void {
  for (const styleName of ['scratch2', 'scratch3', 'xyo'] as const) {
    const id = `xyo-render-style-${styleName}`
    if (targetDoc.getElementById(id)) continue
    const el = targetDoc.createElement('style')
    el.id = id
    el.textContent = getStyleCss(styleName)
    targetDoc.head.appendChild(el)
  }
}

/**
 * Default export mirrors the scratchblocks module object.
 */
const scratchblocks = {
  init,
  allLanguages,
  loadLanguages,
  stringify,
  fromJSON,
  Label,
  Icon,
  Input,
  Block,
  Comment,
  Glow,
  Script,
  Document,
  DocumentView,
  newView,
  read,
  parse,
  replace,
  render,
  renderSVGString,
  renderMatching,
  appendStyles,
  getStyleCss,
  blockPath,
  translatePath,
}

export default scratchblocks
