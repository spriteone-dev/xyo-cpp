// Diagnostic for selection-copy-paste-swap failures (:190 source-white, :218 text click).
// READ-ONLY probe: reproduces the original fixed coordinates, dumps real RGBA,
// canvas size, and Undo/Redo pixels to separate "fixture/coordinate mismatch"
// from "product destroys source". Does NOT modify product code.
import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4257'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

async function canvasSize(): Promise<{ width: number; height: number }> {
  return await page.evaluate(() => {
    const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
    return { width: target.width, height: target.height }
  })
}

async function toScreen(x: number, y: number): Promise<{ x: number; y: number }> {
  const box = await page.getByTestId('bitmap-editor-canvas').boundingBox()
  if (!box) throw new Error('Missing bitmap canvas')
  const size = await canvasSize()
  return { box, x: box.x + (x / size.width) * box.width, y: box.y + (y / size.height) * box.height } as unknown as {
    x: number
    y: number
  }
}

async function toScreenInfo(
  x: number,
  y: number,
): Promise<{ x: number; y: number; box: { x: number; y: number; width: number; height: number } }> {
  const box = await page.getByTestId('bitmap-editor-canvas').boundingBox()
  if (!box) throw new Error('Missing bitmap canvas')
  const size = await canvasSize()
  return { x: box.x + (x / size.width) * box.width, y: box.y + (y / size.height) * box.height, box }
}

async function pixel(x: number, y: number): Promise<number[]> {
  return await page.evaluate(([px, py]) => {
    const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
    return Array.from(target.getContext('2d')!.getImageData(px, py, 1, 1).data)
  }, [x, y])
}

async function regionSummary(x0: number, y0: number, x1: number, y1: number, step = 5) {
  return await page.evaluate(
    ([ax, ay, bx, by, st]) => {
      const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
      const ctx = target.getContext('2d')!
      const w = target.width
      const h = target.height
      let opaque = 0
      let transparent = 0
      let whiteOpaque = 0
      const samples: string[] = []
      for (let y = ay; y <= by; y += st) {
        for (let x = ax; x <= bx; x += st) {
          if (x < 0 || y < 0 || x >= w || y >= h) {
            samples.push(`(${x},${y})=OOB`)
            continue
          }
          const d = Array.from(ctx.getImageData(x, y, 1, 1).data)
          if (d[3] === 0) transparent += 1
          else {
            opaque += 1
            if (d[0] === 255 && d[1] === 255 && d[2] === 255 && d[3] === 255) whiteOpaque += 1
          }
        }
      }
      // Exact row through y=ay for red-channel visualization (ruler, 1px steps)
      const reds: string[] = []
      for (let x = Math.max(0, ax); x <= Math.min(w - 1, bx); x += 1) {
        const d = Array.from(ctx.getImageData(x, ay, 1, 1).data)
        reds.push(`${x}:${d[0]},${d[1]},${d[2]},${d[3]}`)
      }
      return { canvasW: w, canvasH: h, opaque, transparent, whiteOpaque, redRow: reds.join(' ') }
    },
    [x0, y0, x1, y1, step] as unknown as undefined,
  )
}

async function waitForStatus(text: string) {
  await page.waitForFunction(
    (want) => document.body.textContent?.includes(want as string) ?? false,
    text as unknown as undefined,
    { timeout: 10_000 },
  )
}

describe('DIAG selection-copy-paste-swap fixture vs product', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4257', '--strictPort'], {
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
    browser = await launchBrowser({ args: ['--no-sandbox', '--disable-dev-shm-usage'] })
    page = await browser.newPage({ viewport: { width: 1280, height: 800 } })
    await page.goto(base, { waitUntil: 'networkidle' })
    await page.getByTestId('main-tab-costumes').click()
    await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible' })
    await page.getByRole('button', { name: 'ビットマップに変換' }).click()
    await page.getByTestId('bitmap-editor-canvas').waitFor({ state: 'visible' })
  }, 60_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('surveys canvas + background content before painting', async () => {
    const size = await canvasSize()
    console.log(`DIAG canvasSize=${size.width}x${size.height}`)
    const full = await regionSummary(0, 0, size.width - 1, size.height - 1, 40)
    console.log(
      `DIAG background-survey step40 opaque=${full.opaque} transparent=${full.transparent} whiteOpaque=${full.whiteOpaque}`,
    )
    // Fixed-coordinate audit: are the original fixtures inside the canvas?
    console.log(`DIAG (400,400) inside=${400 < size.width && 400 < size.height}`)
    console.log(`DIAG (1200,900) inside=${1200 < size.width && 900 < size.height}`)
    const around400 = await regionSummary(340, 340, 460, 460, 10)
    console.log(
      `DIAG pre-paint 340..460 opaque=${around400.opaque} transparent=${around400.transparent} whiteOpaque=${around400.whiteOpaque}`,
    )
    const fixed = await toScreenInfo(1200, 900)
    const insideBox =
      fixed.x >= fixed.box.x &&
      fixed.x <= fixed.box.x + fixed.box.width &&
      fixed.y >= fixed.box.y &&
      fixed.y <= fixed.box.y + fixed.box.height
    console.log(
      `DIAG toScreen(1200,900)=${fixed.x.toFixed(1)},${fixed.y.toFixed(1)} canvasBox=${JSON.stringify(fixed.box)} insideBox=${insideBox}`,
    )
    expect(true).toBe(true)
  }, 60_000)

  it('reproduces the copy/paste flow with RGBA dumps', async () => {
    const size = await canvasSize()
    console.log(`DIAG canvasSize=${size.width}x${size.height}`)
    const zoomOut = page.getByRole('button', { name: 'Zoom out' }).first()
    for (let i = 0; i < 10; i += 1) await zoomOut.click()
    await page.waitForFunction(() => {
      const label = document.querySelector('[aria-label="Reset zoom"]')?.textContent ?? ''
      return label.includes('25%')
    }, null, { timeout: 10_000 })

    await page.getByTestId('bitmap-tool-brush').click()
    const paintHex = await page.getByLabel('Paint color', { exact: true }).inputValue()
    const paintRgb = [0, 1, 2].map((i) => parseInt(paintHex.slice(1 + i * 2, 3 + i * 2), 16))
    console.log(`DIAG paintHex=${paintHex}`)

    // Pre-paint background at the dot + paste-surround positions.
    console.log(`DIAG pre-paint (400,400)=${JSON.stringify(await pixel(400, 400))}`)
    console.log(`DIAG pre-paint (390,390)=${JSON.stringify(await pixel(390, 390))}`)
    console.log(`DIAG pre-paint (410,410)=${JSON.stringify(await pixel(410, 410))}`)

    const dot = await toScreen(400, 400)
    await page.mouse.move(dot.x, dot.y)
    await page.mouse.down()
    await page.mouse.up()
    await waitForStatus('Bitmap edit saved')
    console.log(`DIAG post-dot (400,400)=${JSON.stringify(await pixel(400, 400))} expect=${JSON.stringify([...paintRgb, 255])}`)
    const scanDot = await regionSummary(400, 340, 400, 460, 1)
    console.log(`DIAG post-dot column x=400 redRow: ${scanDot.redRow}`)

    await page.getByTestId('bitmap-tool-select').click()
    const a = await toScreen(380, 380)
    const b = await toScreen(420, 420)
    await page.mouse.move(a.x, a.y)
    await page.mouse.down()
    await page.mouse.move(b.x, b.y, { steps: 12 })
    await page.mouse.up()
    await page.getByTestId('bitmap-selection').waitFor({ state: 'visible' })
    const selBox = await page.getByTestId('bitmap-selection').boundingBox()
    console.log(`DIAG selection overlay screen box=${JSON.stringify(selBox)}`)
    console.log(`DIAG post-copy-select (400,400)=${JSON.stringify(await pixel(400, 400))}`)
    console.log(`DIAG post-copy-select (390,390)=${JSON.stringify(await pixel(390, 390))}`)

    await page.getByTestId('copy-costume-selection').click()
    await waitForStatus('Bitmap selection copied')
    console.log(`DIAG post-copy (400,400)=${JSON.stringify(await pixel(400, 400))} (copy must not mutate)`)
    console.log(`DIAG paste disabled=${await page.getByTestId('paste-costume-selection').isDisabled()}`)

    await page.getByTestId('paste-costume-selection').click()
    await waitForStatus('Bitmap selection pasted')
    const afterDot = await pixel(400, 400)
    const afterDup = await pixel(410, 410)
    console.log(`DIAG post-paste (400,400)=${JSON.stringify(afterDot)} expect=${JSON.stringify([...paintRgb, 255])}`)
    console.log(`DIAG post-paste (410,410)=${JSON.stringify(afterDup)} expect=${JSON.stringify([...paintRgb, 255])}`)
    const scanPaste = await regionSummary(400, 380, 400, 430, 1)
    console.log(`DIAG post-paste column x=400 redRow: ${scanPaste.redRow}`)
    const area = await regionSummary(380, 380, 430, 430, 5)
    console.log(`DIAG post-paste 380..430 opaque=${area.opaque} transparent=${area.transparent} whiteOpaque=${area.whiteOpaque}`)
    const selBox2 = await page.getByTestId('bitmap-selection').boundingBox()
    console.log(`DIAG post-paste selection overlay screen box=${JSON.stringify(selBox2)}`)

    // Undo peels the paste only; Redo re-applies it.
    await page.getByRole('button', { name: 'Undo' }).first().click()
    await waitForStatus('Asset undo')
    console.log(`DIAG post-undo (400,400)=${JSON.stringify(await pixel(400, 400))}`)
    console.log(`DIAG post-undo (410,410)=${JSON.stringify(await pixel(410, 410))} expect=[0,0,0,0]`)
    const redo = page.getByRole('button', { name: 'Redo' }).first()
    if (await redo.isDisabled()) {
      console.log('DIAG redo disabled after undo (no redo entry)')
    } else {
      await redo.click()
      await waitForStatus('Asset redo')
      console.log(`DIAG post-redo (400,400)=${JSON.stringify(await pixel(400, 400))}`)
      console.log(`DIAG post-redo (410,410)=${JSON.stringify(await pixel(410, 410))}`)
      // Restore undone state for later tests.
      await page.getByRole('button', { name: 'Undo' }).first().click()
      await waitForStatus('Asset undo')
    }
    expect(true).toBe(true)
  }, 120_000)

  it('checks center-derived text click point', async () => {
    const size = await canvasSize()
    const cx = Math.floor(size.width / 2)
    const cy = Math.floor(size.height / 2)
    console.log(`DIAG center=(${cx},${cy}) canvas=${size.width}x${size.height}`)
    await page.getByTestId('bitmap-tool-text').click()
    const center = await toScreenInfo(cx, cy)
    console.log(`DIAG toScreen(center)=${center.x.toFixed(1)},${center.y.toFixed(1)} box=${JSON.stringify(center.box)}`)
    await page.mouse.click(center.x, center.y)
    const appeared = await page
      .locator('[data-inline-text-editor]')
      .waitFor({ state: 'visible', timeout: 5_000 })
      .then(() => true)
      .catch(() => false)
    console.log(`DIAG center-click textarea visible=${appeared}`)
    if (appeared) await page.keyboard.press('Escape')
    expect(true).toBe(true)
  }, 60_000)
})
