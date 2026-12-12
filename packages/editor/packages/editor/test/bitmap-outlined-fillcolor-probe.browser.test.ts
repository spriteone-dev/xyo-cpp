import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

// Dedicated probe for the fixed behavior:
// scratch-paint bit rect/oval `styleRect/styleOval` uses a single `this.color`
// (= fillColor state) for both passes, so Outlined strokes with the FILL color
// and the shared `bitBrushSize`. This probe drives the real editor with
// fill=#ff0000 / stroke=#0000ff and asserts the Outlined rect contour is FILL
// (red), not stroke (blue).
const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4297'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

// Artboard canvas coords (960x720 sprite artboard, center 480,360).
const BOX = { x1: 280, y1: 260, x2: 480, y2: 360 }
const CENTER = { x: 380, y: 310 }
const TOP_MIDDLE = { x: 380, y: 260 }

async function canvasSize(): Promise<{ width: number; height: number }> {
  return await page.evaluate(() => {
    const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
    return { width: target.width, height: target.height }
  })
}

async function canvasRectLive(): Promise<{ left: number; top: number; width: number; height: number }> {
  return await page.evaluate(() => {
    const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
    const rect = target.getBoundingClientRect()
    return { left: rect.left, top: rect.top, width: rect.width, height: rect.height }
  })
}

async function toScreen(x: number, y: number): Promise<{ x: number; y: number }> {
  // Live transform: fresh rect + backing size per call (no cached mapping).
  const rect = await canvasRectLive()
  const size = await canvasSize()
  const scaleX = rect.width / size.width
  const scaleY = rect.height / size.height
  if (Math.abs(scaleX - scaleY) / Math.max(scaleX, 1e-9) > 0.02) {
    throw new Error(`Non-uniform canvas mapping scaleX=${scaleX} scaleY=${scaleY}`)
  }
  const sx = rect.left + (x / size.width) * rect.width
  const sy = rect.top + (y / size.height) * rect.height
  // Strict hit: the mapped client point must sit inside the live canvas rect
  // and elementFromPoint must resolve to the bitmap canvas itself (proves the
  // drag point is truly canvas内, not covered by a toolbar/overlay).
  if (sx < rect.left || sx > rect.left + rect.width || sy < rect.top || sy > rect.top + rect.height) {
    throw new Error(`Canvas point (${x},${y}) maps outside live canvas rect`)
  }
  const hit = await page.evaluate(([px, py]) => {
    const el = document.elementFromPoint(px as number, py as number) as HTMLElement | null
    return { testid: el?.getAttribute?.('data-testid') ?? null, tag: el?.tagName ?? 'NONE' }
  }, [sx, sy] as unknown as undefined)
  if (hit.testid !== 'bitmap-editor-canvas') {
    throw new Error(`elementFromPoint miss at canvas (${x},${y}): ${hit.tag}#${hit.testid}`)
  }
  return { x: sx, y: sy }
}

async function pixel(x: number, y: number): Promise<number[]> {
  return await page.evaluate(([px, py]) => {
    const target = document.querySelector<HTMLCanvasElement>('[data-testid="bitmap-editor-canvas"]')!
    return Array.from(target.getContext('2d')!.getImageData(px, py, 1, 1).data)
  }, [x, y])
}

async function dragCanvas(from: { x: number; y: number }, to: { x: number; y: number }, steps = 12) {
  const a = await toScreen(from.x, from.y)
  const b = await toScreen(to.x, to.y)
  await page.mouse.move(a.x, a.y)
  await page.mouse.down()
  await page.mouse.move(b.x, b.y, { steps })
  await page.mouse.up()
}

async function waitForStatus(text: string) {
  await page.waitForFunction(
    (want) => document.body.textContent?.includes(want as string) ?? false,
    text as unknown as undefined,
    { timeout: 10_000 },
  )
}

async function openBitmap() {
  await page.goto(base, { waitUntil: 'networkidle' })
  await page.getByTestId('main-tab-costumes').click()
  await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible' })
  await page.getByRole('button', { name: 'ビットマップに変換' }).click()
  await page.getByTestId('bitmap-editor-canvas').waitFor({ state: 'visible' })
  // Current reference: bitmap res2 Paper reset is scale 0.5 = UI "100%"
  // (the old `Zoom out` -> "25%" expectation was the legacy CSS magnification;
  // the current floor is Paper 0.333 = UI "67%"). Settle on the independent
  // reset instead of zooming out.
  await page.getByRole('button', { name: 'Reset zoom' }).click()
  await page.waitForFunction(() => {
    const label = document.querySelector('[aria-label="Reset zoom"]')?.textContent ?? ''
    return label.includes('100%')
  }, null, { timeout: 15_000 })
  // Prove the independent-probe precondition live: bitmap res2 backing with
  // reset scale 0.5 (rect ~= backing * 0.5), so every drag point below maps
  // inside the real canvas.
  const size = await canvasSize()
  const rect = await canvasRectLive()
  const scale = rect.width / size.width
  console.log(`PROBE viewport backing=${size.width}x${size.height} rect=${Math.round(rect.width)}x${Math.round(rect.height)} scale=${scale.toFixed(3)}`)
  if (size.width !== 960 || size.height !== 720) {
    throw new Error(`Expected bitmap res2 960x720 backing, got ${size.width}x${size.height}`)
  }
  if (Math.abs(scale - 0.5) > 0.06) {
    throw new Error(`Expected bitmap res2 reset scale ~0.5 at 100%, got ${scale}`)
  }
}

describe('outlined rect color-source probe (fill=red stroke=blue)', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4297', '--strictPort'], {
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
  }, 60_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('records the real Outlined contour color for fill=#ff0000 stroke=#0000ff', async () => {
    await openBitmap()
    await page.getByTestId('bitmap-tool-rect').click()
    await page.getByTestId('bitmap-shape-mode-outlined').click()
    await page.getByLabel('Bitmap paint style').selectOption('solid')
    await page.getByLabel('Paint color', { exact: true }).fill('#ff0000')
    await page.getByLabel('Stroke color', { exact: true }).fill('#0000ff')
    for (const name of ['Transparent fill', 'Transparent stroke'] as const) {
      const toggle = page.getByRole('button', { name })
      if ((await toggle.getAttribute('aria-pressed')) === 'true') await toggle.click()
    }
    // Outlined width is the shared brush size (`bitBrushSize`), not Stroke width.
    const brushSize = page.getByLabel('Brush size')
    await brushSize.fill('14')
    await brushSize.press('Tab')
    const beforeCenter = await pixel(CENTER.x, CENTER.y)
    await dragCanvas({ x: BOX.x1, y: BOX.y1 }, { x: BOX.x2, y: BOX.y2 })
    await waitForStatus('Bitmap edit saved')
    const edge = await pixel(TOP_MIDDLE.x, TOP_MIDDLE.y)
    const center = await pixel(CENTER.x, CENTER.y)
    console.log(`PROBE outlined-rect fill=#ff0000 stroke=#0000ff edge=${edge.join(',')} center=${center.join(',')} beforeCenter=${beforeCenter.join(',')}`)
    // Reference (scratch-paint bit rect styleRect): Outlined uses this.color =
    // fillColor state, so the contour is FILL (red) even though stroke is blue.
    expect(edge[0]).toBeGreaterThan(200)
    expect(edge[1]).toBeLessThan(80)
    expect(edge[2]).toBeLessThan(80)
    // Interior stays untouched in Outlined mode (both implementations agree here).
    expect(center).toEqual(beforeCenter)
  }, 90_000)
})
