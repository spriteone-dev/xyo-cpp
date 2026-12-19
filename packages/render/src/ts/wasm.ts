// WASM C++ core loader and typed bridge for @xyo/render

export interface XyoRenderWasmRaw {
  cwrap: (name: string, returnType: string | null, argTypes: string[]) => (...args: any[]) => any
  UTF8ToString: (ptr: number, maxBytesToRead?: number) => string
  stringToUTF8: (str: string, outPtr: number, maxBytesToWrite: number) => void
  lengthBytesUTF8: (str: string) => number
  _xyo_render_alloc: (size: number) => number
  _xyo_render_free: (ptr: number) => void
  addFunction?: (fn: Function, sig: string) => number
  removeFunction?: (ptr: number) => void
}

export interface XyoRenderBridge {
  raw: XyoRenderWasmRaw
  loadLanguage: (code: string, json: string) => number
  hasLanguage: (code: string) => number
  listLanguagesJson: () => string
  parseJson: (code: string, langsCsv: string, inlineMode: number) => string
  stringify: (code: string, langsCsv: string, inlineMode: number) => string
  translate: (code: string, langsCsv: string, targetLang: string, inlineMode: number) => string
  translateJson: (code: string, langsCsv: string, targetLang: string, inlineMode: number) => string
  docJsonStringify: (docJson: string) => string
  docJsonTranslate: (docJson: string, targetLang: string) => string
  renderSvg: (
    code: string,
    style: string,
    langsCsv: string,
    scale: number,
    inlineMode: number,
    includeStyle: number,
  ) => string
  renderDocJsonSvg: (docJson: string, style: string, scale: number, includeStyle: number) => string
  lastWidth: () => number
  lastHeight: () => number
  lastError: () => string
  styleCss: (style: string) => string
  astroBlockPath: (kind: string, width: number, height: number, headHeight: number) => string
  astroTranslatePath: (path: string, dx: number, dy: number) => string
  setMeasureCallback: (
    fn: ((text: string, font: string, isScratch2: boolean) => number) | null,
  ) => void
}

let cachedBridge: XyoRenderBridge | null = null
let initPromise: Promise<XyoRenderBridge> | null = null
let activeMeasureFnPtr: number | null = null

/**
 * Allocate UTF-8 strings on the WASM heap (avoiding stack overflow on large inputs/JSON).
 */
function withHeapStrings<T>(
  mod: XyoRenderWasmRaw,
  strings: string[],
  fn: (ptrs: number[]) => T,
): T {
  const ptrs: number[] = []
  try {
    for (const s of strings) {
      const len = mod.lengthBytesUTF8(s) + 1
      const ptr = mod._xyo_render_alloc(len)
      if (!ptr) throw new Error('WASM heap allocation failed')
      mod.stringToUTF8(s, ptr, len)
      ptrs.push(ptr)
    }
    return fn(ptrs)
  } finally {
    for (const ptr of ptrs) {
      mod._xyo_render_free(ptr)
    }
  }
}

function createBridge(mod: XyoRenderWasmRaw): XyoRenderBridge {
  const cwrap = mod.cwrap.bind(mod)
  const setMeasureCbRaw = cwrap('xyo_render_set_measure_cb', null, ['number'])

  const loadLanguageRaw = cwrap('xyo_render_load_language', 'number', ['number', 'number'])
  const hasLanguageRaw = cwrap('xyo_render_has_language', 'number', ['number'])
  const listLanguagesJsonRaw = cwrap('xyo_render_list_languages_json', 'number', [])
  const parseJsonRaw = cwrap('xyo_render_parse_json', 'number', ['number', 'number', 'number'])
  const stringifyRaw = cwrap('xyo_render_stringify', 'number', ['number', 'number', 'number'])
  const translateRaw = cwrap('xyo_render_translate', 'number', [
    'number',
    'number',
    'number',
    'number',
  ])
  const translateJsonRaw = cwrap('xyo_render_translate_json', 'number', [
    'number',
    'number',
    'number',
    'number',
  ])
  const docJsonStringifyRaw = cwrap('xyo_render_doc_json_stringify', 'number', ['number'])
  const docJsonTranslateRaw = cwrap('xyo_render_doc_json_translate', 'number', ['number', 'number'])
  const renderSvgRaw = cwrap('xyo_render_svg', 'number', [
    'number',
    'number',
    'number',
    'number',
    'number',
    'number',
  ])
  const renderDocJsonSvgRaw = cwrap('xyo_render_doc_json_svg', 'number', [
    'number',
    'number',
    'number',
    'number',
  ])
  const lastWidthRaw = cwrap('xyo_render_last_width', 'number', [])
  const lastHeightRaw = cwrap('xyo_render_last_height', 'number', [])
  const lastErrorRaw = cwrap('xyo_render_last_error', 'number', [])
  const styleCssRaw = cwrap('xyo_render_style_css', 'number', ['number'])
  const astroBlockPathRaw = cwrap('xyo_astro_block_path', 'number', [
    'number',
    'number',
    'number',
    'number',
  ])
  const astroTranslatePathRaw = cwrap('xyo_astro_translate_path', 'number', [
    'number',
    'number',
    'number',
  ])

  const readStr = (ptr: number) => (ptr ? mod.UTF8ToString(ptr) : '')

  const bridge: XyoRenderBridge = {
    raw: mod,
    loadLanguage: (code, json) =>
      withHeapStrings(mod, [code, json], ([pCode, pJson]) => loadLanguageRaw(pCode, pJson)),
    hasLanguage: (code) => withHeapStrings(mod, [code], ([pCode]) => hasLanguageRaw(pCode)),
    listLanguagesJson: () => readStr(listLanguagesJsonRaw()),
    parseJson: (code, langsCsv, inlineMode) =>
      withHeapStrings(mod, [code, langsCsv], ([pCode, pLangs]) =>
        readStr(parseJsonRaw(pCode, pLangs, inlineMode)),
      ),
    stringify: (code, langsCsv, inlineMode) =>
      withHeapStrings(mod, [code, langsCsv], ([pCode, pLangs]) =>
        readStr(stringifyRaw(pCode, pLangs, inlineMode)),
      ),
    translate: (code, langsCsv, targetLang, inlineMode) =>
      withHeapStrings(mod, [code, langsCsv, targetLang], ([pCode, pLangs, pTarget]) =>
        readStr(translateRaw(pCode, pLangs, pTarget, inlineMode)),
      ),
    translateJson: (code, langsCsv, targetLang, inlineMode) =>
      withHeapStrings(mod, [code, langsCsv, targetLang], ([pCode, pLangs, pTarget]) =>
        readStr(translateJsonRaw(pCode, pLangs, pTarget, inlineMode)),
      ),
    docJsonStringify: (docJson) =>
      withHeapStrings(mod, [docJson], ([pDoc]) => readStr(docJsonStringifyRaw(pDoc))),
    docJsonTranslate: (docJson, targetLang) =>
      withHeapStrings(mod, [docJson, targetLang], ([pDoc, pTarget]) =>
        readStr(docJsonTranslateRaw(pDoc, pTarget)),
      ),
    renderSvg: (code, style, langsCsv, scale, inlineMode, includeStyle) =>
      withHeapStrings(mod, [code, style, langsCsv], ([pCode, pStyle, pLangs]) =>
        readStr(renderSvgRaw(pCode, pStyle, pLangs, scale, inlineMode, includeStyle)),
      ),
    renderDocJsonSvg: (docJson, style, scale, includeStyle) =>
      withHeapStrings(mod, [docJson, style], ([pDoc, pStyle]) =>
        readStr(renderDocJsonSvgRaw(pDoc, pStyle, scale, includeStyle)),
      ),
    lastWidth: () => lastWidthRaw(),
    lastHeight: () => lastHeightRaw(),
    lastError: () => readStr(lastErrorRaw()),
    styleCss: (style) => withHeapStrings(mod, [style], ([pStyle]) => readStr(styleCssRaw(pStyle))),
    astroBlockPath: (kind, width, height, headHeight) =>
      withHeapStrings(mod, [kind], ([pKind]) =>
        readStr(astroBlockPathRaw(pKind, width, height, headHeight)),
      ),
    astroTranslatePath: (path, dx, dy) =>
      withHeapStrings(mod, [path], ([pPath]) => readStr(astroTranslatePathRaw(pPath, dx, dy))),
    setMeasureCallback(fn) {
      if (activeMeasureFnPtr !== null && mod.removeFunction) {
        setMeasureCbRaw(0)
        mod.removeFunction(activeMeasureFnPtr)
        activeMeasureFnPtr = null
      }
      if (fn && mod.addFunction) {
        const ptr = mod.addFunction(
          (textPtr: number, textLen: number, fontPtr: number, fontLen: number, isS2: number) => {
            const text = mod.UTF8ToString(textPtr, textLen)
            const font = mod.UTF8ToString(fontPtr, fontLen)
            return fn(text, font, isS2 !== 0)
          },
          'dppppi',
        )
        activeMeasureFnPtr = ptr
        setMeasureCbRaw(ptr)
      }
    },
  }

  // Automatically wire browser Canvas 2D text measurement if available
  if (typeof document !== 'undefined' && typeof document.createElement === 'function') {
    try {
      const canvas = document.createElement('canvas')
      const ctx = canvas.getContext('2d')
      if (ctx) {
        const cache = new Map<string, number>()
        bridge.setMeasureCallback((text, font, isS2) => {
          const key = `${font}\0${isS2 ? 1 : 0}\0${text}`
          const hit = cache.get(key)
          if (hit !== undefined) return hit
          ctx.font = font
          const w = ctx.measureText(text).width
          const out = isS2 ? (w + 0.5) | 0 : w
          cache.set(key, out)
          return out
        })
      }
    } catch {
      // Fallback to built-in C++ proportional metrics
    }
  }

  return bridge
}

async function resolveWasmOptions(
  moduleOptions?: Record<string, unknown>,
): Promise<Record<string, unknown>> {
  const opts: Record<string, unknown> = { ...moduleOptions }
  if (opts.wasmBinary || opts.locateFile) {
    return opts
  }
  const wasmUrl = new URL('../../dist/xyo_render.wasm', import.meta.url)
  // In Node/Bun/Astro SSR, read the binary directly (resolving through package root if bundled into .prerender/chunks)
  if (typeof process !== 'undefined' && process.versions?.node) {
    try {
      const fs = await import('node:fs')
      const path = await import('node:path')
      const { fileURLToPath } = await import('node:url')
      const candidates: string[] = []
      if (wasmUrl.protocol === 'file:') {
        candidates.push(fileURLToPath(wasmUrl))
      }
      try {
        const { createRequire } = await import('node:module')
        const req = createRequire(import.meta.url)
        const pkgJsonPath = req.resolve('@xyo/render/package.json')
        candidates.push(path.join(path.dirname(pkgJsonPath), 'dist/xyo_render.wasm'))
      } catch {
        // Ignore if not resolved via package name
      }
      for (const candidate of candidates) {
        if (fs.existsSync(candidate)) {
          opts.wasmBinary = fs.readFileSync(candidate)
          return opts
        }
      }
    } catch {
      // Fall through to URL locateFile
    }
  }
  opts.locateFile = (file: string) =>
    file.endsWith('.wasm') ? wasmUrl.href : new URL(`../../dist/${file}`, import.meta.url).href
  return opts
}

export async function initWasm(moduleOptions?: Record<string, unknown>): Promise<XyoRenderBridge> {
  if (cachedBridge) return cachedBridge
  if (!initPromise) {
    initPromise = (async () => {
      // @ts-expect-error Generated Emscripten ES module
      const factoryMod = await import('../../dist/xyo_render.mjs')
      const createModule = factoryMod.default ?? factoryMod
      const opts = await resolveWasmOptions(moduleOptions)
      const mod: XyoRenderWasmRaw = await createModule(opts)
      cachedBridge = createBridge(mod)
      return cachedBridge
    })()
  }
  return initPromise
}

export function getWasmSync(): XyoRenderBridge {
  if (!cachedBridge) {
    throw new Error(
      '@xyo/render WASM module is not initialized yet. Call `await init()` before synchronous APIs.',
    )
  }
  return cachedBridge
}

export function isWasmReady(): boolean {
  return cachedBridge !== null
}
