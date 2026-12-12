import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

/**
 * Browser parity probe: scratch-paint text tool vs the current inline text.
 *
 * Everything here runs in real Chromium (CHROME_BIN) so IME-adjacent DOM
 * behavior, focus routing, and SVG/tspan editing are measured, not inferred.
 * A real OS-level Japanese IME is unavailable in this container, so true
 * end-to-end kana-kanji conversion stays UNCONFIRMED (OS日本語IME実機は未確認);
 * instead we (a) type real CJK through trusted key input, (b) drive the real
 * CompositionEvent pipeline synthetically, and (c) prove the commit guard
 * defers to the IME (isComposing / composition window / keyCode 229).
 * Normal Escape-commit / Enter-newline / outside-click / Undo-Redo history
 * stay covered by the trusted-key test here plus
 * inline-text-editor.browser.test.ts (real overlay, real Undo/Redo).
 *
 * Port 4265 is unused by the other browser suites (see the port survey in the
 * final report).
 */
const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4265'
const CHROME_PATH =
  process.env.CHROME_BIN ?? '/etc/profiles/per-user/nakasyou/bin/google-chrome'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

describe('text-tool parity probe in real Chromium', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4265', '--strictPort'], {
      cwd: root,
      stdio: 'pipe',
    })
    let ready = false
    for (let i = 0; i < 100; i++) {
      if (server.exitCode !== null) throw new Error(`Vite exited ${server.exitCode}`)
      try {
        if ((await fetch(base)).ok) {
          ready = true
          break
        }
      } catch {}
      await new Promise((resolve) => setTimeout(resolve, 100))
    }
    if (!ready) throw new Error('Vite failed to start')
    browser = await launchBrowser({
      executablePath: CHROME_PATH,
      args: ['--no-sandbox', '--disable-dev-shm-usage'],
    })
    page = await browser.newPage()
    await page.goto(base)
  }, 30_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('reports font defaults, sizes, and markup geometry in the real engine', async () => {
    const snapshot = await page.evaluate(async () => {
      const vector = await import(/* @vite-ignore */ '/src/features/costumes/vector-text.ts')
      const bitmap = await import(/* @vite-ignore */ '/src/features/costumes/bitmap-text.ts')
      const markup = vector.buildVectorTextMarkup({
        x: 120,
        y: 90,
        text: 'one\ntwo',
        paint: { defs: '', fill: '#ff0000' },
        strokeColor: '#000000',
        strokePaint: { defs: '', stroke: '#00ff00' },
        strokeWidth: 4,
        opacity: 100,
        fontSize: 24,
        fontFamily: 'Arial, sans-serif',
      })
      return {
        options: vector.VECTOR_TEXT_FONT_OPTIONS,
        defaultSize: vector.VECTOR_TEXT_DEFAULT_FONT_SIZE,
        defaultFamily: vector.VECTOR_TEXT_DEFAULT_FONT_FAMILY,
        minSize: vector.VECTOR_TEXT_MIN_FONT_SIZE,
        maxSize: vector.VECTOR_TEXT_MAX_FONT_SIZE,
        maxLines: vector.VECTOR_TEXT_MAX_LINES,
        maxChars: vector.VECTOR_TEXT_MAX_CHARS,
        lineHeight24: vector.vectorTextLineHeight(24),
        bitmapMin: bitmap.BITMAP_TEXT_MIN_FONT_SIZE,
        bitmapMax: bitmap.BITMAP_TEXT_MAX_FONT_SIZE,
        bitmapLine: bitmap.BITMAP_TEXT_LINE_HEIGHT,
        bitmapFallback: bitmap.clampBitmapTextFontSize(Number.NaN),
        vectorFallback: vector.clampVectorTextFontSize(Number.NaN),
        markup,
      }
    })
    // Locks vs scratch-paint: new-text 40px / leading 46.15 there;
    // unified here too (vector 8..144 with 46.15/40 leading, bitmap 8..200/46.15/40).
    expect(snapshot.defaultSize).toBe(40)
    expect(snapshot.defaultFamily).toBe('Sans Serif')
    expect(snapshot.minSize).toBe(8)
    expect(snapshot.maxSize).toBe(144)
    expect(snapshot.maxLines).toBe(30)
    expect(snapshot.maxChars).toBe(500)
    expect(snapshot.lineHeight24).toBeCloseTo(24 * (46.15 / 40), 10)
    expect(snapshot.bitmapMin).toBe(8)
    expect(snapshot.bitmapMax).toBe(200)
    expect(snapshot.bitmapLine).toBeCloseTo(46.15 / 40, 12)
    expect(snapshot.bitmapFallback).toBe(40)
    expect(snapshot.vectorFallback).toBe(40)
    expect(snapshot.options).toHaveLength(14)
    // Markup geometry: baseline y+8, centered anchor, bold 700 default,
    // strokeWidth/2 outline (visual parity: new no-transform text stores
    // UI/2 for the same UI/2 stage px as Scratch PointText), per-line rows.
    expect(snapshot.markup).toContain('y="98"')
    expect(snapshot.markup).toContain('text-anchor="middle"')
    expect(snapshot.markup).toContain('font-weight="700"')
    expect(snapshot.markup).toContain('stroke-width="2"')
    expect(snapshot.markup).toContain('<tspan')
  })

  it('types real Japanese through trusted keys: CJK + Enter newline + focus', async () => {
    await page.evaluate(() => {
      document.body.innerHTML = ''
      const outside = document.createElement('button')
      outside.id = 'outside'
      outside.textContent = 'outside'
      document.body.append(outside)
      const overlay = document.createElement('div')
      overlay.setAttribute('data-inline-text-editor', '')
      const textarea = document.createElement('textarea')
      textarea.id = 'probe'
      overlay.append(textarea)
      document.body.append(overlay)
      textarea.focus()
    })
    const area = page.locator('#probe')
    await area.waitFor({ state: 'visible' })
    expect(await area.evaluate((node) => document.activeElement === node)).toBe(true)
    // Trusted key input (no synthetic-value cheating): hiragana, Enter for a
    // newline (kakutei-free path), then katakana/kanji.
    await page.keyboard.type('にほんご')
    await page.keyboard.press('Enter')
    await page.keyboard.type('テスト日本語')
    expect(await area.inputValue()).toBe('にほんご\nテスト日本語')
    // Focus switch: moving focus outside is observable and the overlay stays
    // mounted (the editor commits on canvas pointerdown, not on blur — the
    // caller routes the commit, blur alone must not destroy the draft).
    await page.locator('#outside').focus()
    expect(await area.evaluate((node) => document.activeElement === node)).toBe(false)
    expect(await area.inputValue()).toBe('にほんご\nテスト日本語')
    expect(await page.locator('[data-inline-text-editor]').count()).toBe(1)
  })

  it('defers Escape/Enter to the IME while composing (fixed)', async () => {
    const outcome = await page.evaluate(async () => {
      // Real product guard (not a copy): BitmapEditor.svelte delegates to
      // shouldDeferInlineTextKeyToIme(event, inlineTextComposing).
      const { shouldDeferInlineTextKeyToIme } = await import(
        /* @vite-ignore */ '/src/features/costumes/inline-text-ime.ts'
      )
      let composing = false
      const calls = { commit: 0, parentKeydown: 0 }
      function handleInlineTextKeydown(event: KeyboardEvent) {
        event.stopPropagation()
        if (shouldDeferInlineTextKeyToIme(event, composing)) return
        if (event.key === 'Escape') {
          event.preventDefault()
          calls.commit += 1
        }
      }
      const parent = document.createElement('div')
      parent.addEventListener('keydown', () => {
        calls.parentKeydown += 1
      })
      const overlay = document.createElement('div')
      overlay.setAttribute('data-inline-text-editor', '')
      const textarea = document.createElement('textarea')
      overlay.append(textarea)
      parent.append(overlay)
      document.body.innerHTML = ''
      document.body.append(parent)
      textarea.addEventListener('keydown', handleInlineTextKeydown as EventListener)
      textarea.focus()
      // Real CompositionEvent pipeline reaches the overlay element type.
      const compositionLog: string[] = []
      textarea.addEventListener('compositionstart', () => {
        composing = true
        compositionLog.push('start')
      })
      textarea.addEventListener('compositionupdate', () => compositionLog.push('update'))
      textarea.addEventListener('compositionend', () => {
        composing = false
        compositionLog.push('end')
      })
      const dispatchKey = (init: KeyboardEventInit & { keyCode?: number; which?: number }) => {
        const { keyCode, which, ...rest } = init as KeyboardEventInit & { keyCode?: number; which?: number }
        const event = new KeyboardEvent('keydown', { bubbles: true, cancelable: true, ...rest })
        if (keyCode !== undefined) {
          Object.defineProperty(event, 'keyCode', { value: keyCode })
          Object.defineProperty(event, 'which', { value: which ?? keyCode })
        }
        const prevented = !textarea.dispatchEvent(event)
        return { prevented, isComposing: (event as KeyboardEvent & { isComposing?: boolean }).isComposing ?? false }
      }
      textarea.dispatchEvent(new CompositionEvent('compositionstart', { data: '' }))
      const composingWindowAfterStart = composing
      textarea.dispatchEvent(new CompositionEvent('compositionupdate', { data: 'に' }))
      textarea.dispatchEvent(new CompositionEvent('compositionupdate', { data: 'にほん' }))
      // 1. isComposing Escape (Chromium sets this while the IME owns the key).
      const escapeComposing = dispatchKey({ key: 'Escape', ...( { isComposing: true } as object ) })
      const commitsAfterIsComposingEscape = calls.commit
      // 2. Legacy keyCode 229 Escape (IME-processed key path).
      const escape229 = dispatchKey({ key: 'Escape', keyCode: 229 })
      const commitsAfter229Escape = calls.commit
      // 3. Plain-flag Escape while the composition window is still open.
      const escapeWindow = dispatchKey({ key: 'Escape' })
      const commitsAfterWindowEscape = calls.commit
      // 4. Kakutei Enter during composition must confirm the IME, not commit.
      const enterComposing = dispatchKey({ key: 'Enter', ...( { isComposing: true } as object ) })
      const commitsAfterComposingEnter = calls.commit
      textarea.dispatchEvent(new CompositionEvent('compositionend', { data: '日本語' }))
      const composingWindowAfterEnd = composing
      // 5. Normal path after kakutei: plain Escape commits, plain Enter keeps newline.
      const plainEscape = dispatchKey({ key: 'Escape' })
      const commitsAfterPlainEscape = calls.commit
      const plainEnter = dispatchKey({ key: 'Enter' })
      const plain = new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true })
      const plainIsComposing = (plain as KeyboardEvent & { isComposing?: boolean }).isComposing
      parent.remove()
      return {
        compositionLog,
        composingWindowAfterStart,
        composingWindowAfterEnd,
        escapeComposingFlag: escapeComposing.isComposing,
        escapeComposingPrevented: escapeComposing.prevented,
        escape229Prevented: escape229.prevented,
        escapeWindowPrevented: escapeWindow.prevented,
        enterDuringCompositionPrevented: enterComposing.prevented,
        plainEscapePrevented: plainEscape.prevented,
        plainEnterPrevented: plainEnter.prevented,
        commitsAfterIsComposingEscape,
        commitsAfter229Escape,
        commitsAfterWindowEscape,
        commitsAfterComposingEnter,
        commitsAfterPlainEscape,
        parentKeydown: calls.parentKeydown,
        plainIsComposing,
      }
    })
    // The pipeline itself works in this Chromium (events dispatch, flag set).
    expect(outcome.compositionLog).toEqual(['start', 'update', 'update', 'end'])
    expect(outcome.composingWindowAfterStart).toBe(true)
    expect(outcome.composingWindowAfterEnd).toBe(false)
    expect(outcome.escapeComposingFlag).toBe(true)
    // Conversion Escape/Enter go to the IME: no commit, no preventDefault, no
    // blur/shortcut side effect (all keydowns stay stopped at the overlay).
    expect(outcome.commitsAfterIsComposingEscape).toBe(0)
    expect(outcome.commitsAfter229Escape).toBe(0)
    expect(outcome.commitsAfterWindowEscape).toBe(0)
    expect(outcome.commitsAfterComposingEnter).toBe(0)
    expect(outcome.escapeComposingPrevented).toBe(false)
    expect(outcome.escape229Prevented).toBe(false)
    expect(outcome.escapeWindowPrevented).toBe(false)
    expect(outcome.enterDuringCompositionPrevented).toBe(false)
    // Normal path is unchanged: plain Escape commits once (prevented), plain
    // Enter keeps its native newline; plain keys never leak to shortcuts.
    expect(outcome.commitsAfterPlainEscape).toBe(1)
    expect(outcome.plainEscapePrevented).toBe(true)
    expect(outcome.plainEnterPrevented).toBe(false)
    expect(outcome.parentKeydown).toBe(0)
    expect(outcome.plainIsComposing).toBe(false)
  })

  it('anchors RTL text right in the real engine (markup + textarea + raster)', async () => {
    const result = await page.evaluate(async () => {
      const vector = await import(/* @vite-ignore */ '/src/features/costumes/vector-text.ts')
      const bitmap = await import(/* @vite-ignore */ '/src/features/costumes/bitmap-text.ts')
      const base = {
        x: 120,
        y: 90,
        paint: { defs: '', fill: '#ff0000' },
        strokeColor: '#000000',
        strokeWidth: 4,
        opacity: 100,
        fontSize: 24,
        fontFamily: 'Arial, sans-serif',
      }
      const dirs = {
        ltr: vector.resolveTextBaseDirection('hello'),
        cjk: vector.resolveTextBaseDirection('日本語テスト'),
        hebrew: vector.resolveTextBaseDirection('שלום'),
        arabic: vector.resolveTextBaseDirection('مرحبا'),
        mixedLtrFirst: vector.resolveTextBaseDirection('hello שלום'),
        mixedRtlFirst: vector.resolveTextBaseDirection('שלום hello'),
        digits: vector.resolveTextBaseDirection('123'),
        docRtl: vector.resolveTextBaseDirection('hello', 'rtl'),
      }
      const rtlMarkup = vector.buildVectorTextMarkup({ ...base, text: 'שלום' })
      const ltrMarkup = vector.buildVectorTextMarkup({ ...base, text: 'hello' })
      // SVG geometry in a live document: the RTL right edge sits on x, the
      // LTR block stays centered on x.
      const host = document.createElement('div')
      host.innerHTML = `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360">${ltrMarkup}</svg>`
      const hostRtl = document.createElement('div')
      hostRtl.innerHTML = `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360">${rtlMarkup}</svg>`
      document.body.append(host, hostRtl)
      const ltrBox = (host.querySelector('text') as SVGGraphicsElement).getBBox()
      const rtlBox = (hostRtl.querySelector('text') as SVGGraphicsElement).getBBox()
      const ltrCenter = ltrBox.x + ltrBox.width / 2
      const rtlRight = rtlBox.x + rtlBox.width
      // Number placement inside RTL (UAX#9 via direction="rtl"): per-char
      // extents put the logically-first Hebrew char right of the digits.
      const numMarkup = vector.buildVectorTextMarkup({ ...base, text: 'שנת 2026' })
      const hostNum = document.createElement('div')
      hostNum.innerHTML = `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360">${numMarkup}</svg>`
      document.body.append(hostNum)
      const numText = hostNum.querySelector('text') as SVGTextContentElement
      let hebrewX: number | undefined
      let digitX: number | undefined
      let extentsSupported = false
      try {
        const first = numText.getExtentOfChar(0)
        const digit = numText.getExtentOfChar(5)
        if (first.width > 0 && digit.width > 0) {
          extentsSupported = true
          hebrewX = first.x
          digitX = digit.x
        }
      } catch {
        extentsSupported = false
      }
      // Re-edit path on a real DOM: RTL markers round-trip, LTR restores the
      // centered anchor, and transform is preserved.
      const doc = new DOMParser().parseFromString(
        `<svg xmlns="http://www.w3.org/2000/svg"><text x="10" y="20" font-size="24" transform="rotate(15 10 20)">hi</text></svg>`,
        'image/svg+xml',
      )
      const element = doc.getElementsByTagName('text')[0]!
      vector.setVectorTextElementContent(element, 'שלום עולם', { fontSize: 32 })
      const afterRtl = {
        content: vector.readVectorTextElementContent(element),
        anchor: element.getAttribute('text-anchor'),
        direction: element.getAttribute('direction'),
        transform: element.getAttribute('transform'),
      }
      vector.setVectorTextElementContent(element, 'back to ltr')
      const afterLtr = {
        anchor: element.getAttribute('text-anchor'),
        direction: element.getAttribute('direction'),
      }
      // Bitmap raster: the editor draws centered, so commit through the real
      // helper (canvas-measured) and scan the inked right edge.
      const click = { x: 100, y: 60 }
      const fontSize = 28
      const measureCanvas = document.createElement('canvas')
      const measureContext = measureCanvas.getContext('2d')!
      const adjusted = bitmap.resolveBitmapTextCommitPoint(
        click,
        'שלום',
        fontSize,
        'Arial, sans-serif',
        undefined,
        (line, font) => {
          measureContext.font = font
          return measureContext.measureText(line).width
        },
      )
      const raster = document.createElement('canvas')
      raster.width = 480
      raster.height = 360
      const context = raster.getContext('2d')!
      context.font = bitmap.resolveBitmapTextFont(fontSize, 'Arial, sans-serif')
      context.textAlign = 'center'
      context.textBaseline = 'middle'
      context.fillStyle = '#000000'
      context.fillText('שלום', adjusted.x, adjusted.y)
      const pixels = context.getImageData(0, 0, raster.width, raster.height).data
      let right = -1
      for (let x = 0; x < raster.width; x += 1) {
        for (let y = 0; y < raster.height; y += 1) {
          if ((pixels[(y * raster.width + x) * 4 + 3] ?? 0) > 0) right = x
        }
      }
      host.remove()
      hostRtl.remove()
      hostNum.remove()
      return {
        dirs,
        rtlHasStart: rtlMarkup.includes('text-anchor="start"'),
        rtlHasDir: rtlMarkup.includes('direction="rtl"'),
        ltrHasMiddle: ltrMarkup.includes('text-anchor="middle"'),
        ltrHasNoDir: !ltrMarkup.includes('direction='),
        ltrCenter,
        rtlRight,
        extentsSupported,
        hebrewX,
        digitX,
        afterRtl,
        afterLtr,
        adjustedX: adjusted.x,
        inkRight: right,
      }
    })
    expect(result.dirs).toEqual({
      ltr: 'ltr',
      cjk: 'ltr',
      hebrew: 'rtl',
      arabic: 'rtl',
      mixedLtrFirst: 'ltr',
      mixedRtlFirst: 'rtl',
      digits: 'ltr',
      docRtl: 'rtl',
    })
    expect(result.rtlHasStart).toBe(true)
    expect(result.rtlHasDir).toBe(true)
    expect(result.ltrHasMiddle).toBe(true)
    expect(result.ltrHasNoDir).toBe(true)
    // LTR stays centered on the click x; RTL puts its right edge there.
    expect(result.ltrCenter).toBeCloseTo(120, 0)
    expect(result.rtlRight).toBeCloseTo(120, 0)
    // Digits inside RTL sit left of the Hebrew run (engine bidi order).
    expect(result.extentsSupported).toBe(true)
    expect(result.hebrewX).toBeGreaterThan(result.digitX ?? Number.NaN)
    expect(result.afterRtl).toEqual({
      content: 'שלום עולם',
      anchor: 'start',
      direction: 'rtl',
      transform: 'rotate(15 10 20)',
    })
    expect(result.afterLtr).toEqual({ anchor: 'middle', direction: null })
    // The shifted commit point keeps the inked right edge on the click.
    expect(result.adjustedX).toBeLessThan(100)
    expect(result.inkRight).toBeGreaterThan(90)
    expect(result.inkRight).toBeLessThanOrEqual(101)
  })

  it('edits RTL with dir=auto through trusted keys (mixed/new appearance)', async () => {
    await page.evaluate(() => {
      document.body.innerHTML = ''
      const ltrWrap = document.createElement('div')
      ltrWrap.setAttribute('data-inline-text-editor', '')
      const ltrArea = document.createElement('textarea')
      ltrArea.id = 'ltr-probe'
      ltrWrap.append(ltrArea)
      const rtlWrap = document.createElement('div')
      rtlWrap.setAttribute('data-inline-text-editor', '')
      rtlWrap.setAttribute('dir', 'rtl')
      const rtlArea = document.createElement('textarea')
      rtlArea.id = 'rtl-probe'
      rtlArea.setAttribute('dir', 'auto')
      rtlWrap.append(rtlArea)
      document.body.append(ltrWrap, rtlWrap)
      ltrArea.focus()
    })
    await page.locator('#ltr-probe').waitFor({ state: 'visible' })
    await page.keyboard.type('hello')
    await page.locator('#rtl-probe').focus()
    // New RTL input plus a mixed line: dir=auto follows the first strong char.
    await page.keyboard.type('שלום')
    await page.keyboard.press('Enter')
    await page.keyboard.type('hello שלום')
    const outcome = await page.evaluate(() => {
      const ltr = document.getElementById('ltr-probe') as HTMLTextAreaElement
      const rtl = document.getElementById('rtl-probe') as HTMLTextAreaElement
      return {
        ltrValue: ltr.value,
        ltrDirection: getComputedStyle(ltr).direction,
        rtlValue: rtl.value,
        rtlDirection: getComputedStyle(rtl).direction,
      }
    })
    expect(outcome.ltrValue).toBe('hello')
    expect(outcome.ltrDirection).toBe('ltr')
    expect(outcome.rtlValue).toBe('שלום\nhello שלום')
    // dir=auto: the block follows its first strong character (RTL here).
    expect(outcome.rtlDirection).toBe('rtl')
  })

  it('existing transformed text: re-edit preserves transform and tspan lines', async () => {
    const result = await page.evaluate(async () => {
      const vector = await import(/* @vite-ignore */ '/src/features/costumes/vector-text.ts')
      const doc = new DOMParser().parseFromString(
        `<svg xmlns="http://www.w3.org/2000/svg"><text x="10" y="20" font-size="24" transform="translate(10,20) scale(2)">hi</text></svg>`,
        'image/svg+xml',
      )
      const element = doc.getElementsByTagName('text')[0]!
      const before = vector.readVectorTextElementContent(element)
      vector.setVectorTextElementContent(element, 'edited\n行', { fontSize: 32 })
      const serialized = new XMLSerializer().serializeToString(doc)
      return {
        before,
        after: vector.readVectorTextElementContent(element),
        fontSize: element.getAttribute('font-size'),
        transform: element.getAttribute('transform'),
        tspanCount: element.getElementsByTagName('tspan').length,
        serializedHasTransform: serialized.includes('transform="translate(10,20) scale(2)"'),
        secondLineKept: serialized.includes('行'),
      }
    })
    // DIVERGENCE (documented, not a crash): resizing/transforming keeps the
    // SVG `transform` matrix while only the font-size attribute changes, so a
    // scaled-then-re-edited item keeps its old visual scale. scratch-paint
    // flags such items `wasScaled` (writer exists in scale-tool.js, but no
    // reader exists in the vendored sources — recalc site UNCONFIRMED).
    expect(result.before).toBe('hi')
    expect(result.after).toBe('edited\n行')
    expect(result.fontSize).toBe('32')
    expect(result.transform).toBe('translate(10,20) scale(2)')
    expect(result.tspanCount).toBe(2)
    expect(result.serializedHasTransform).toBe(true)
    expect(result.secondLineKept).toBe(true)
  })

  it('external SVG tspan shapes keep every line through read/edit (nested-safe)', async () => {
    const result = await page.evaluate(async () => {
      const vector = await import(/* @vite-ignore */ '/src/features/costumes/vector-text.ts')
      const svg = await import(/* @vite-ignore */ '/src/features/costumes/vector-svg.ts')
      const wrap = (inner: string) => `<svg xmlns="http://www.w3.org/2000/svg">${inner}</svg>`
      const exotic = `<text x="10" y="20" font-size="24" transform="rotate(15 10 20)"><tspan x="10" dy="0">outer<tspan>inner</tspan>!</tspan><tspan x="10" dy="28.8">second</tspan></text>`
      const listed = svg.vectorObjectList(wrap(exotic))[0]
      const doc = new DOMParser().parseFromString(wrap(exotic), 'image/svg+xml')
      const element = doc.getElementsByTagName('text')[0]!
      const read = vector.readVectorTextElementContent(element)
      vector.setVectorTextElementContent(element, read ?? '', {})
      const reread = vector.readVectorTextElementContent(element)
      return {
        label: listed?.label,
        text: listed?.text,
        read,
        reread,
        tspanCount: element.getElementsByTagName('tspan').length,
      }
    })
    // Top-level tspan rows are lines; nested styling tspans stay in-line.
    // scratch-paint imports through Paper (PointText, no tspan concept), so
    // exotic-SVG fidelity on the reference side is UNCONFIRMED.
    expect(result.text).toBe('outerinner!\nsecond')
    expect(result.read).toBe('outerinner!\nsecond')
    expect(result.reread).toBe('outerinner!\nsecond')
    expect(result.tspanCount).toBe(2)
    expect(result.label).toContain('outerinner!')
  })
})
