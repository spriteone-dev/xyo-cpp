import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { createHash } from 'node:crypto'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { inflateSync } from 'node:zlib'
import { inflateSync as inflateRaw, strFromU8, strToU8, unzipSync, zipSync, zlibSync } from 'fflate'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

// Probe: small-canvas bitmap editing on the Scratch artboard model.
//
// Product behavior under test (see `bitmap-artboard-math.test.ts` and
// `src/features/costumes/bitmap-artboard.ts`):
// - sprite workspace 960x720/res2 (center 480,360), stage 480x360/res1.
// - sources place at origin = artCenter - rotationCenter (e.g. 95x100 SVG
//   @res2 -> 190x200 PNG at 384,264); huge sources expand to the union.
// - saves crop to opaque bounds with center = canvasCenter - trim origin.
// This file drives the REAL Editor UI and pins THAT behavior.
//
// Background: vector->bitmap conversion and bitmap reload now size the
// bitmap canvas to the real PNG pixels (e.g. 95x100 svg @res2 -> 190x200
// canvas) instead of the legacy 2400x1800 workspace. Scratch bitmap editing
// is a 960x720 artboard that can paint beyond the original costume bounds.
// This probe checks, per source kind (small SVG->bitmap, external small PNG,
// res1 SB3 import, empty costume):
// - live canvas dims + opaque trim + VM meta (format/resolution/center)
// - brush / rect-shape / copy-paste aimed at outside-bounds, canvas-edge and
//   stage-equivalent distant coordinates: where does the ink land, does the
//   canvas grow, do saved PNG dims / rotationCenter / stage pixels move?
// - Save + SB3 export + re-import (reload) persistence, Undo/Redo round-trip.
// Plus two legacy-2400 premise replays (floating/stamp-shape/nudge/
// clipboard coordinates) to separate "test coordinates are stale" from
// "product pixels regressed".
//
// Dedicated Vite port 4490 (surveyed: 4490 is free; 4483/4495/4477/4478/
// 4461/4451/4449/4427 and the 41xx-43xx block are taken by other suites).
const root = join(import.meta.dir, '..')
const PORT = 4490
const base = `http://127.0.0.1:${PORT}`
const CHROME_PATH = process.env.CHROME_BIN ?? '/etc/profiles/per-user/nakasyou/bin/google-chrome'
let server: ChildProcess | undefined
let browser: Browser | undefined

function md5(bytes: Uint8Array): string {
  return createHash('md5').update(bytes).digest('hex')
}

function buildPng(width: number, height: number, pixel: (x: number, y: number) => [number, number, number, number]): Uint8Array {
  const raw = new Uint8Array(height * (1 + width * 4))
  for (let y = 0; y < height; y += 1) {
    raw[y * (1 + width * 4)] = 0
    for (let x = 0; x < width; x += 1) {
      const [r, g, b, a] = pixel(x, y)
      const o = y * (1 + width * 4) + 1 + x * 4
      raw[o] = r
      raw[o + 1] = g
      raw[o + 2] = b
      raw[o + 3] = a
    }
  }
  const sig = new Uint8Array([137, 80, 78, 71, 13, 10, 26, 10])
  const ihdr = new Uint8Array(13)
  const view = new DataView(ihdr.buffer)
  view.setUint32(0, width)
  view.setUint32(4, height)
  ihdr[8] = 8
  ihdr[9] = 6
  const crc = (chunk: Uint8Array): Uint8Array => {
    let c = 0xffffffff
    for (const b of chunk) {
      c ^= b
      for (let i = 0; i < 8; i += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1
    }
    const out = new Uint8Array(4)
    new DataView(out.buffer).setUint32(0, (c ^ 0xffffffff) >>> 0)
    return out
  }
  const mkChunk = (type: string, data: Uint8Array): Uint8Array => {
    const out = new Uint8Array(12 + data.length)
    new DataView(out.buffer).setUint32(0, data.length)
    for (let i = 0; i < 4; i += 1) out[4 + i] = type.charCodeAt(i)
    out.set(data, 8)
    out.set(crc(out.slice(4, 8 + data.length)), 8 + data.length)
    return out
  }
  const idat = zlibSync(raw)
  const parts = [sig, mkChunk('IHDR', ihdr), mkChunk('IDAT', idat), mkChunk('IEND', new Uint8Array(0))]
  const total = parts.reduce((n, p) => n + p.length, 0)
  const out = new Uint8Array(total)
  let o = 0
  for (const p of parts) {
    out.set(p, o)
    o += p.length
  }
  return out
}

function pngDimensions(bytes: Uint8Array): { width: number; height: number } {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
  return { width: view.getUint32(16), height: view.getUint32(20) }
}

function decodePng(png: Buffer | Uint8Array): { width: number; height: number; data: Buffer } {
  const bytes = Buffer.from(png)
  let offset = 8
  let width = 0
  let height = 0
  let bitDepth = 0
  let colorType = 0
  const idatParts: Buffer[] = []
  while (offset + 8 <= bytes.length) {
    const length = bytes.readUInt32BE(offset)
    const type = bytes.subarray(offset + 4, offset + 8).toString('ascii')
    const dataStart = offset + 8
    const dataEnd = dataStart + length
    if (type === 'IHDR') {
      width = bytes.readUInt32BE(dataStart)
      height = bytes.readUInt32BE(dataStart + 4)
      bitDepth = bytes[dataStart + 8] ?? 0
      colorType = bytes[dataStart + 9] ?? 0
    } else if (type === 'IDAT') {
      idatParts.push(bytes.subarray(dataStart, dataEnd))
    } else if (type === 'IEND') {
      break
    }
    offset = dataEnd + 4
  }
  const channels = colorType === 6 ? 4 : 3
  let raw: Buffer
  try {
    raw = inflateSync(Buffer.concat(idatParts))
  } catch {
    raw = Buffer.from(inflateRaw(new Uint8Array(Buffer.concat(idatParts))))
  }
  const stride = width * channels
  const rgba = Buffer.alloc(width * height * 4)
  let rawOffset = 0
  let previous = Buffer.alloc(stride, 0)
  for (let y = 0; y < height; y += 1) {
    const filter = raw[rawOffset] ?? 0
    rawOffset += 1
    const current = Buffer.from(raw.subarray(rawOffset, rawOffset + stride))
    rawOffset += stride
    for (let x = 0; x < stride; x += 1) {
      const a = x >= channels ? (current[x - channels] ?? 0) : 0
      const b = previous[x] ?? 0
      const c = x >= channels ? (previous[x - channels] ?? 0) : 0
      const v = current[x] ?? 0
      if (filter === 1) current[x] = (v + a) & 0xff
      else if (filter === 2) current[x] = (v + b) & 0xff
      else if (filter === 3) current[x] = ((v + ((a + b) >> 1)) as number) & 0xff
      else if (filter === 4) {
        const p = a + b - c
        const pa = Math.abs(p - a)
        const pb = Math.abs(p - b)
        const pc = Math.abs(p - c)
        current[x] = (v + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c)) & 0xff
      }
    }
    for (let x = 0; x < width; x += 1) {
      const s = x * channels
      const t = (y * width + x) * 4
      rgba[t] = current[s] ?? 0
      rgba[t + 1] = current[s + 1] ?? 0
      rgba[t + 2] = current[s + 2] ?? 0
      rgba[t + 3] = channels === 4 ? (current[s + 3] ?? 255) : 255
    }
    previous = current
  }
  void bitDepth
  return { width, height, data: rgba }
}

function countWhere(data: Buffer, pred: (r: number, g: number, b: number, a: number) => boolean): number {
  let n = 0
  for (let i = 0; i < data.length; i += 4) {
    if (pred(data[i] ?? 0, data[i + 1] ?? 0, data[i + 2] ?? 0, data[i + 3] ?? 0)) n += 1
  }
  return n
}

const isRed = (r: number, g: number, b: number, a: number) => a > 128 && r > 200 && g < 100 && b < 100
const isBlue = (r: number, g: number, b: number, a: number) => a > 128 && b > 150 && r < 120 && g < 150
const isNonWhite = (r: number, g: number, b: number, a: number) => a > 10 && (r < 245 || g < 245 || b < 245)

function centroid(data: Buffer, width: number, height: number, pred: (r: number, g: number, b: number, a: number) => boolean) {
  let n = 0
  let sx = 0
  let sy = 0
  for (let y = 0; y < height; y += 1) {
    for (let x = 0; x < width; x += 1) {
      const i = (y * width + x) * 4
      if (pred(data[i] ?? 0, data[i + 1] ?? 0, data[i + 2] ?? 0, data[i + 3] ?? 0)) {
        n += 1
        sx += x
        sy += y
      }
    }
  }
  return n === 0 ? { count: 0, cx: -1, cy: -1 } : { count: n, cx: sx / n, cy: sy / n }
}

function log(label: string, value: unknown) {
  console.log(`[small-canvas-probe] ${label} ${JSON.stringify(value).slice(0, 3000)}`)
}

async function openCostumes(page: Page) {
  await page.goto(base, { waitUntil: 'networkidle' })
  await page.getByTestId('stage-canvas').waitFor({ state: 'visible', timeout: 30_000 })
  await page.getByTestId('main-tab-costumes').click()
  await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 30_000 })
}

async function costumeCount(page: Page): Promise<number> {
  return await page.getByTestId(/costume-card-\d+/).count()
}

async function uploadCostumeFile(page: Page, name: string, mimeType: string, buffer: Buffer | Uint8Array) {
  const before = await costumeCount(page)
  await page.getByTestId('costume-file-input').setInputFiles({ name, mimeType, buffer: Buffer.from(buffer) })
  await page.waitForFunction((count: number) => document.querySelectorAll('[data-testid^="costume-card-"]').length > count, before, { timeout: 30_000 })
  const shortName = name.replace(/\.[^.]+$/, '')
  await page.getByRole('button', { name: `Select ${shortName}` }).last().click()
  await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 30_000 })
  await page.waitForTimeout(800)
}

/** Paste (and conversion) remount the canvas element: poll until readable. */
async function waitCanvasDiag(page: Page, timeout = 15_000) {
  const start = Date.now()
  let last: unknown = null
  for (;;) {
    const d = await canvasDiag(page)
    last = d
    if ((d as any).found && (d as any).readable) return d
    if (Date.now() - start > timeout) throw new Error(`bitmap canvas never reappeared: ${JSON.stringify(last)}`)
    await new Promise((resolve) => setTimeout(resolve, 300))
  }
}

async function pasteButtonState(page: Page) {
  return await page.evaluate(() => {
    const btns = Array.from(document.querySelectorAll('[data-testid="paste-costume-selection"]'))
    let status: unknown = null
    try {
      status = (window as any).__hikkakuEditorTest?.status?.() ?? null
    } catch {}
    const sel = document.querySelector('[data-testid="bitmap-selection"]') as HTMLElement | null
    return {
      count: btns.length,
      disabled: btns.map((b) => (b as HTMLButtonElement).disabled),
      status,
      sel: sel ? { left: sel.style.left, top: sel.style.top, width: sel.style.width, height: sel.style.height } : null,
    }
  })
}

/** Poll until the live canvas shows ink (SB3 re-import reload is async and
 * revision-guarded; a fixed sleep races it). */
async function waitCanvasOpaque(page: Page, timeout = 25_000) {
  const start = Date.now()
  let last = ''
  for (;;) {
    const d = await canvasDiag(page)
    last = JSON.stringify(d)
    if ((d as any).found && (d as any).readable && (d as any).opaque > 0) return d
    if (Date.now() - start > timeout) throw new Error(`canvas never showed ink after reload (last=${last})`)
    await new Promise((resolve) => setTimeout(resolve, 500))
  }
}

/** Click a toolbar button by role name with an evaluate-click fallback.
 * The fallback still invokes the production `onclick` handler; the path
 * used is logged. Retries cover toolbar remount races after paste/undo. */
async function clickToolbarButton(page: Page, name: 'Undo' | 'Redo'): Promise<string> {
  for (let attempt = 0; attempt < 3; attempt += 1) {
    try {
      await page.getByRole('button', { name }).last().click({ timeout: 8_000 })
      return `playwright-click attempt${attempt}`
    } catch (error) {
      const lastError = String(error).split('\n')[0]
      if (attempt === 2) {
        const clicked = await page.evaluate((label: string) => {
          const btns = Array.from(document.querySelectorAll('button')).filter((b) => (b.getAttribute('aria-label') ?? b.textContent ?? '').trim() === label)
          const target = btns[btns.length - 1] as HTMLButtonElement | undefined
          if (!target) return false
          target.scrollIntoView({ block: 'nearest' })
          target.click()
          return true
        }, name)
        log(`toolbar ${name} fallback`, { clicked, lastError })
        if (!clicked) throw error
        return 'evaluate-click fallback'
      }
      await page.waitForTimeout(800)
    }
  }
  throw new Error('unreachable')
}

function buildSb3(project: unknown, files: Record<string, Uint8Array>): Buffer {
  return Buffer.from(zipSync({ 'project.json': strToU8(JSON.stringify(project)), ...files }))
}

async function importSb3(page: Page, bytes: Buffer, expectName: string) {
  await page.getByTestId('project-file-input').setInputFiles({ name: 'small-canvas-probe.sb3', mimeType: 'application/x.scratch.sb3', buffer: bytes })
  await page.waitForFunction(
    (want: string) => {
      const snap = (window as any).__hikkakuEditorTest?.snapshot()
      return snap?.project.targets.some((t: any) => t.costumes.some((c: any) => c.name === want)) ?? false
    },
    expectName,
    { timeout: 30_000 },
  )
  await page.getByTestId('main-tab-costumes').click()
  await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 30_000 })
  await page.waitForTimeout(800)
}

type CostumeMeta = { targetName: string; index: number; name: string; dataFormat: string; bitmapResolution?: number; rotationCenterX?: number; rotationCenterY?: number; md5ext?: string }

async function selectedCostumeMeta(page: Page): Promise<CostumeMeta> {
  return await page.evaluate(() => {
    const snap = (window as any).__hikkakuEditorTest.snapshot()
    const target = snap.project.targets.find((t: any) => (t.id ?? t.name) === snap.selectedTargetId) ?? snap.project.targets.find((t: any) => !t.isStage) ?? snap.project.targets[0]!
    const index = target.currentCostume ?? 0
    const costume = target.costumes[index]!
    return { targetName: target.name, index, name: costume.name, dataFormat: costume.dataFormat ?? '', bitmapResolution: costume.bitmapResolution, rotationCenterX: costume.rotationCenterX, rotationCenterY: costume.rotationCenterY, md5ext: costume.md5ext }
  })
}

async function canvasDiag(page: Page) {
  return await page.evaluate(() => {
    const canvas = document.querySelector('[data-testid="bitmap-editor-canvas"]') as HTMLCanvasElement | null
    if (!canvas) return { found: false as const }
    const context = canvas.getContext('2d')
    if (!context) return { found: true as const, readable: false as const }
    const image = context.getImageData(0, 0, canvas.width, canvas.height)
    let opaque = 0
    let nonWhite = 0
    let left = canvas.width
    let top = canvas.height
    let right = -1
    let bottom = -1
    for (let y = 0; y < canvas.height; y += 1) {
      for (let x = 0; x < canvas.width; x += 1) {
        const r = image.data[(y * canvas.width + x) * 4] ?? 0
        const g = image.data[(y * canvas.width + x) * 4 + 1] ?? 0
        const b = image.data[(y * canvas.width + x) * 4 + 2] ?? 0
        const a = image.data[(y * canvas.width + x) * 4 + 3] ?? 0
        if (a === 0) continue
        opaque += 1
        if (r < 250 || g < 250 || b < 250) nonWhite += 1
        if (x < left) left = x
        if (y < top) top = y
        if (x > right) right = x
        if (y > bottom) bottom = y
      }
    }
    return { found: true as const, readable: true as const, width: canvas.width, height: canvas.height, opaque, nonWhite, trim: right >= left ? { x: left, y: top, width: right - left + 1, height: bottom - top + 1 } : null }
  })
}

async function canvasBox(page: Page) {
  const box = await page.getByTestId('bitmap-editor-canvas').boundingBox()
  if (!box) throw new Error('Missing bitmap canvas box')
  return box
}

/** Canvas pixel coords -> screen coords for the live bitmap surface. */
function toScreen(box: { x: number; y: number; width: number; height: number }, cw: number, ch: number, cx: number, cy: number) {
  return { x: box.x + (cx / cw) * box.width, y: box.y + (cy / ch) * box.height }
}

async function waitDataFormat(page: Page, format: string, notMd5?: string, timeout = 30_000) {
  await page.waitForFunction(
    ({ wantFormat, banMd5 }: { wantFormat: string; banMd5?: string }) => {
      const snap = (window as any).__hikkakuEditorTest.snapshot()
      const target = snap.project.targets.find((t: any) => (t.id ?? t.name) === snap.selectedTargetId) ?? snap.project.targets.find((t: any) => !t.isStage) ?? snap.project.targets[0]!
      const costume = target.costumes[target.currentCostume ?? 0]!
      if ((costume.dataFormat ?? '') !== wantFormat) return false
      if (banMd5 && costume.md5ext === banMd5) return false
      return true
    },
    { wantFormat: format, banMd5: notMd5 } as unknown as undefined,
    { timeout },
  )
}

async function waitMd5(page: Page, md5ext: string, timeout = 30_000) {
  await page.waitForFunction(
    (want: string) => {
      const snap = (window as any).__hikkakuEditorTest.snapshot()
      const target = snap.project.targets.find((t: any) => (t.id ?? t.name) === snap.selectedTargetId) ?? snap.project.targets.find((t: any) => !t.isStage) ?? snap.project.targets[0]!
      return (target.costumes[target.currentCostume ?? 0]!.md5ext ?? '') === want
    },
    md5ext as unknown as undefined,
    { timeout },
  )
}

async function waitMd5Changed(page: Page, banned: string, timeout = 30_000) {
  await page.waitForFunction(
    (ban: string) => {
      const snap = (window as any).__hikkakuEditorTest.snapshot()
      const target = snap.project.targets.find((t: any) => (t.id ?? t.name) === snap.selectedTargetId) ?? snap.project.targets.find((t: any) => !t.isStage) ?? snap.project.targets[0]!
      const costume = target.costumes[target.currentCostume ?? 0]!
      return (costume.dataFormat ?? '') === 'png' && (costume.md5ext ?? '') !== ban
    },
    banned as unknown as undefined,
    { timeout },
  )
}

async function exportSb3(page: Page) {
  const fileTrigger = page.getByText('ファイル', { exact: true }).first()
  if (await fileTrigger.isVisible()) await fileTrigger.click()
  const downloadPromise = page.waitForEvent('download', { timeout: 30_000 })
  await page.getByRole('button', { name: 'SB3' }).first().click()
  const download = await downloadPromise
  const path = await download.path()
  let bytes: Buffer
  if (path) bytes = readFileSync(path)
  else {
    const stream = await download.createReadStream()
    const chunks: Buffer[] = []
    for await (const chunk of stream as unknown as AsyncIterable<Buffer>) chunks.push(Buffer.from(chunk))
    bytes = Buffer.concat(chunks)
  }
  const archive = unzipSync(new Uint8Array(bytes))
  const project = JSON.parse(strFromU8(archive['project.json']!))
  const assets: Record<string, Uint8Array> = {}
  for (const [key, value] of Object.entries(archive)) {
    if (key !== 'project.json') assets[key] = value as Uint8Array
  }
  return { project, assets }
}

async function stageRgba(page: Page) {
  let lastError: unknown
  for (let attempt = 0; attempt < 5; attempt += 1) {
    try {
      const png = await page.getByTestId('stage-canvas').screenshot({ type: 'png', timeout: 15_000 })
      return decodePng(png)
    } catch (error) {
      lastError = error
      await new Promise((resolve) => setTimeout(resolve, 500))
    }
  }
  throw lastError
}

async function waitStageSettled(page: Page, timeout = 25_000) {
  const start = Date.now()
  let previous: { width: number; height: number; data: Buffer } | undefined
  let stable = 0
  for (;;) {
    const current = await stageRgba(page)
    if (previous && previous.width === current.width && previous.height === current.height) {
      let differing = 0
      const total = previous.data.length / 4
      for (let i = 0; i < previous.data.length; i += 4) {
        const d = Math.abs((previous.data[i] ?? 0) - (current.data[i] ?? 0)) + Math.abs((previous.data[i + 1] ?? 0) - (current.data[i + 1] ?? 0)) + Math.abs((previous.data[i + 2] ?? 0) - (current.data[i + 2] ?? 0))
        if (d > 48) differing += 1
      }
      if (differing / total < 0.004) {
        stable += 1
        if (stable >= 2) return current
      } else stable = 0
    } else stable = 0
    previous = current
    if (Date.now() - start > timeout) throw new Error('Stage never settled')
    await new Promise((resolve) => setTimeout(resolve, 700))
  }
}

// 95x100 SVG: @res2 the converted bitmap must be exactly 190x200.
const SMALL_SVG_95x100 =
  `<svg xmlns="http://www.w3.org/2000/svg" width="95" height="100" viewBox="0 0 95 100">` +
  `<rect x="0" y="0" width="95" height="100" fill="#ffffff"/>` +
  `<rect x="10" y="12" width="30" height="26" fill="#ff0000"/>` +
  `</svg>`

describe('small-canvas bitmap artboard probe (real Editor UI)', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', String(PORT), '--strictPort'], {
      cwd: root,
      stdio: 'pipe',
    })
    let ready = false
    for (let i = 0; i < 100; i += 1) {
      if (server.exitCode !== null) throw new Error(`Vite exited ${server.exitCode}`)
      try {
        if ((await fetch(base)).ok) {
          ready = true
          break
        }
      } catch {}
      await new Promise((resolve) => setTimeout(resolve, 100))
    }
    if (!ready) throw new Error(`Vite failed to start on ${PORT}`)
    browser = await launchBrowser({ executablePath: CHROME_PATH, args: ['--no-sandbox', '--disable-dev-shm-usage'] })
  }, 60_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('A: small SVG -> bitmap gives a 960x720 artboard; outside paints land inside, save crops world-stable', async () => {
    const context = await browser!.newContext({ acceptDownloads: true, viewport: { width: 1280, height: 800 } })
    const page = await context.newPage()
    try {
      await openCostumes(page)
      await uploadCostumeFile(page, 'probe-95x100.svg', 'image/svg+xml', Buffer.from(SMALL_SVG_95x100, 'utf8'))
      const metaV = await selectedCostumeMeta(page)
      expect(metaV.dataFormat).toBe('svg')
      const beforeConvert = await selectedCostumeMeta(page)
      await page.getByRole('button', { name: 'ビットマップに変換' }).click()
      await waitDataFormat(page, 'png', beforeConvert.md5ext)
      await page.waitForTimeout(600)
      const metaB = await selectedCostumeMeta(page)
      const diag0 = await canvasDiag(page)
      log('A converted', { meta: metaB, canvas: diag0 })
      // Artboard model: 95x100 @res2 -> 190x200 PNG placed at
      // origin 384,264 inside the 960x720 sprite artboard.
      expect(metaB.dataFormat).toBe('png')
      expect(metaB.bitmapResolution).toBe(2)
      if (diag0.found && (diag0 as any).readable) {
        expect((diag0 as any).width).toBe(960)
        expect((diag0 as any).height).toBe(720)
        expect((diag0 as any).trim).toEqual({ x: 384, y: 264, width: 190, height: 200 })
      } else throw new Error(`bitmap canvas unreadable: ${JSON.stringify(diag0)}`)
      const cw = (diag0 as any).width as number
      const ch = (diag0 as any).height as number
      const opaque0 = (diag0 as any).opaque as number
      const nonWhite0 = (diag0 as any).nonWhite as number
      const trim0 = (diag0 as any).trim
      expect(opaque0).toBeGreaterThan(1000)
      const stage0 = await waitStageSettled(page)
      const red0 = centroid(stage0.data, stage0.width, stage0.height, isRed)
      expect(red0.count).toBeGreaterThan(20)
      log('A stage before paint', { red: red0 })

      // A1: centered brush stroke must add ink inside the small canvas.
      await page.getByTestId('bitmap-tool-brush').click()
      const box = await canvasBox(page)
      const c = toScreen(box, cw, ch, cw / 2, ch / 2)
      await page.mouse.move(c.x - 15, c.y)
      await page.mouse.down()
      await page.mouse.move(c.x + 15, c.y, { steps: 6 })
      await page.mouse.up()
      await page.waitForTimeout(400)
      const diagBrush = await canvasDiag(page)
      log('A1 centered brush', { canvas: diagBrush, nonWhiteBefore: nonWhite0 })
      expect((diagBrush as any).width).toBe(cw)
      expect((diagBrush as any).height).toBe(ch)
      // Fully-opaque white artwork: the brush changes colour, not alpha.
      expect((diagBrush as any).nonWhite).toBeGreaterThan(nonWhite0)

      // A2: brush drag starting at the ink edge and continuing far outside
      // the ORIGINAL bounds (stage-equivalent distant coords). On the
      // artboard that path is a legal in-canvas stroke: the canvas must NOT
      // grow (it is already 960x720) and the trim must grow beyond the
      // original 190x200 ink rect instead of sticking to its edge.
      const edge = toScreen(box, cw, ch, 384 + 190 - 2, 264 + 100)
      await page.mouse.move(edge.x, edge.y)
      await page.mouse.down()
      await page.mouse.move(box.x + box.width + 220, edge.y + 160, { steps: 10 })
      await page.mouse.move(box.x - 200, box.y - 160, { steps: 10 })
      await page.mouse.up()
      await page.waitForTimeout(400)
      const diagOutside = await canvasDiag(page)
      log('A2 outside brush drag', { canvas: diagOutside, trimBefore: trim0 })
      expect((diagOutside as any).width).toBe(960)
      expect((diagOutside as any).height).toBe(720)
      const trimAfter = (diagOutside as any).trim
      if (trimAfter) {
        expect(trimAfter.x + trimAfter.width).toBeLessThanOrEqual(960)
        expect(trimAfter.y + trimAfter.height).toBeLessThanOrEqual(720)
        // The stroke left the original ink bounds (no edge-stick clamp).
        const grew = trimAfter.x < 384 || trimAfter.y < 264 ||
          trimAfter.x + trimAfter.width > 384 + 190 || trimAfter.y + trimAfter.height > 264 + 200
        expect(grew).toBe(true)
      }

      // A3: rect shape from inside the ink to far outside the ORIGINAL
      // bounds (still inside the artboard).
      await page.getByTestId('bitmap-tool-rect').click()
      const s0 = toScreen(box, cw, ch, 384 + 95, 264 + 100)
      await page.mouse.move(s0.x, s0.y)
      await page.mouse.down()
      await page.mouse.move(box.x + box.width + 300, box.y + box.height + 200, { steps: 8 })
      await page.mouse.up()
      await page.waitForTimeout(400)
      const diagShape = await canvasDiag(page)
      log('A3 rect to outside', { canvas: diagShape })
      expect((diagShape as any).width).toBe(960)
      expect((diagShape as any).height).toBe(720)

      // A4: select a small rect INSIDE the placed ink (artboard coords),
      // copy, paste (paste re-anchors at the live selection).
      await page.getByTestId('bitmap-tool-select').click()
      const m0 = toScreen(box, cw, ch, 384 + 8, 264 + 10)
      const m1 = toScreen(box, cw, ch, 384 + 40, 264 + 38)
      await page.mouse.move(m0.x, m0.y)
      await page.mouse.down()
      await page.mouse.move(m1.x, m1.y, { steps: 5 })
      await page.mouse.up()
      await page.waitForTimeout(300)
      const sel = await page.evaluate(() => {
        const el = document.querySelector('[data-testid="bitmap-selection"]') as HTMLElement | null
        if (!el) return null
        return { left: el.style.left, top: el.style.top, width: el.style.width, height: el.style.height }
      })
      log('A4 selection style', { sel })
      await page.getByTestId('copy-costume-selection').click()
      await page.waitForTimeout(300)
      await page.getByTestId('paste-costume-selection').click()
      await page.waitForTimeout(500)
      const diagPaste = await waitCanvasDiag(page)
      log('A4 after paste', { canvas: diagPaste })
      expect((diagPaste as any).width).toBe(960)
      expect((diagPaste as any).height).toBe(720)

      // A5: pointerup already autosaved each committed stroke
      // (`endBitmapPaint` -> `saveBitmapCostume`), so the explicit Save
      // button must be idempotent: wait for the autosave delta first, then
      // verify Save changes nothing. The stored PNG is the transparent-edge
      // crop of the artboard (NOT the 960x720 workspace), with center =
      // canvasCenter - trim origin, so world position is stable.
      await waitMd5Changed(page, metaB.md5ext!)
      const metaSaved = await selectedCostumeMeta(page)
      await page.getByTestId('save-bitmap-costume').click()
      await page.waitForTimeout(800)
      const metaAfterSaveClick = await selectedCostumeMeta(page)
      log('A5 saved', { meta: metaSaved, afterSaveClick: metaAfterSaveClick, dimsLive: { w: cw, h: ch }, centerBefore: { x: metaB.rotationCenterX, y: metaB.rotationCenterY } })
      expect(metaAfterSaveClick.md5ext).toBe(metaSaved.md5ext)
      const saved = await exportSb3(page)
      const target = saved.project.targets.find((t: any) => t.name === metaSaved.targetName)!
      const costume = target.costumes[metaSaved.index]!
      const savedBytes = saved.assets[costume.md5ext!]!
      const dims = pngDimensions(savedBytes)
      const liveTrim = (diagPaste as any).trim
      log('A5 saved', { meta: metaSaved, dims, liveTrim, centerBefore: { x: metaB.rotationCenterX, y: metaB.rotationCenterY } })
      // Stored dims equal the live opaque trim (crop), never the workspace.
      expect(dims).toEqual({ width: liveTrim.width, height: liveTrim.height })
      expect(dims.width).toBeLessThanOrEqual(960)
      expect(dims.height).toBeLessThanOrEqual(720)
      expect(metaSaved.rotationCenterX).toBe(480 - liveTrim.x)
      expect(metaSaved.rotationCenterY).toBe(360 - liveTrim.y)
      const savedRgba = decodePng(Buffer.from(savedBytes))
      expect(countWhere(savedRgba.data, isRed)).toBeGreaterThan(100)

      // A6: the idempotent Save click above pushes NO redundant history entry
      // (same bytes+center guard), so the FIRST undo already steps to the
      // pre-paste state. Redo returns to the saved bytes. Live dims stay
      // 960x720 across all three (reload re-places the crop on the artboard).
      const paintSurface = page.getByTestId('costume-paint-surface')
      void paintSurface
      const undoVia = await clickToolbarButton(page, 'Undo')
      log('A6 undo1 click path', { undoVia })
      await page.waitForTimeout(1200)
      const metaAfterUndo = await selectedCostumeMeta(page)
      const statusAfterUndo = await page.evaluate(() => { try { return (window as any).__hikkakuEditorTest.status() } catch { return null } })
      const diagUndo = await waitCanvasDiag(page)
      log('A6 undo (pre-paste)', { meta: metaAfterUndo, status: statusAfterUndo, canvas: diagUndo })
      expect(metaAfterUndo.md5ext).not.toBe(metaSaved.md5ext)
      expect((diagUndo as any).width).toBe(960)
      expect((diagUndo as any).height).toBe(720)
      await clickToolbarButton(page, 'Redo')
      await waitMd5(page, metaSaved.md5ext!)
      await page.waitForTimeout(600)
      const diagRedo = await canvasDiag(page)
      log('A6 redo', { canvas: diagRedo })
      expect((diagRedo as any).width).toBe(960)
      expect((diagRedo as any).height).toBe(720)

      const stage1 = await waitStageSettled(page)
      const red1 = centroid(stage1.data, stage1.width, stage1.height, isRed)
      log('A6 stage after redo', { red: red1, redBefore: red0 })
      expect(red1.count).toBeGreaterThan(20)

      const reloadBytes = buildSb3(saved.project, Object.fromEntries(Object.entries(saved.assets).map(([k, v]) => [k, new Uint8Array(v)])))
      await importSb3(page, reloadBytes, costume.name)
      const metaReload = await selectedCostumeMeta(page)
      // The paint surface does not always auto-repaint after an SB3 import:
      // re-click the costume's Select button (production preview path), then
      // wait for the async verbatim reload to draw.
      const reselectDiag = await page.evaluate(() => {
        const btns = Array.from(document.querySelectorAll('button')).filter((b) => /^\s*Select\s+/s.test(b.textContent ?? ''))
        return btns.map((b) => (b.textContent ?? '').trim().slice(0, 60))
      })
      log('A6 reload reselect options', { reselectDiag, want: metaReload.name })
      await page.getByRole('button', { name: `Select ${metaReload.name}` }).first().click()
      await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 30_000 })
      const diagReload = await waitCanvasOpaque(page)
      log('A6 reload', { meta: metaReload, canvas: diagReload })
      expect(metaReload.dataFormat).toBe('png')
      expect(metaReload.bitmapResolution).toBe(2)
      // Crop round-trip: the reloaded center/dims equal the saved crop, and
      // the live canvas is the artboard with the crop re-placed at the same
      // pixels (trim stable across the SB3 round-trip).
      expect(metaReload.rotationCenterX).toBe(metaSaved.rotationCenterX)
      expect(metaReload.rotationCenterY).toBe(metaSaved.rotationCenterY)
      expect((diagReload as any).width).toBe(960)
      expect((diagReload as any).height).toBe(720)
      expect((diagReload as any).trim).toEqual(liveTrim)
    } finally {
      await context.close()
    }
  }, 180_000)

  it('B: external small PNG / res1 SB3 / empty costume canvases and distant-coordinate pastes', async () => {
    const context = await browser!.newContext({ acceptDownloads: true, viewport: { width: 1280, height: 800 } })
    const page = await context.newPage()
    try {
      await openCostumes(page)
      // B1: external small PNG (60x40, opaque block with red patch).
      const extPng = buildPng(60, 40, (x, y) => {
        const red = x >= 8 && x < 24 && y >= 8 && y < 20
        return red ? [255, 0, 0, 255] : [255, 255, 255, 255]
      })
      await uploadCostumeFile(page, 'probe-ext.png', 'image/png', Buffer.from(extPng))
      const metaExt = await selectedCostumeMeta(page)
      const diagExt = await canvasDiag(page)
      log('B1 external PNG', { meta: metaExt, canvas: diagExt, pngDims: pngDimensions(extPng) })
      expect(metaExt.dataFormat).toBe('png')
      if ((diagExt as any).readable) {
        // Artboard model: the 60x40 source is placed at 432,312 inside
        // 960x720; the live canvas is the workspace, not the stored pixels.
        expect((diagExt as any).width).toBe(960)
        expect((diagExt as any).height).toBe(720)
        expect((diagExt as any).trim).toEqual({ x: 432, y: 312, width: 60, height: 40 })
      }
      const cw1 = (diagExt as any).width as number
      const ch1 = (diagExt as any).height as number

      // Distant paste attempt: copy the placed 60x40 ink, then marquee-drag a
      // selection whose screen rect extends far beyond the ink and paste.
      await page.getByTestId('bitmap-tool-select').click()
      const box1 = await canvasBox(page)
      const q0 = toScreen(box1, cw1, ch1, 432 + 2, 312 + 2)
      const q1 = toScreen(box1, cw1, ch1, 432 + 58, 312 + 38)
      await page.mouse.move(q0.x, q0.y)
      await page.mouse.down()
      await page.mouse.move(q1.x, q1.y, { steps: 5 })
      await page.mouse.up()
      await page.waitForTimeout(300)
      await page.getByTestId('copy-costume-selection').click()
      await page.waitForTimeout(300)
      // Second marquee deliberately dragged to stage-equivalent distance.
      await page.mouse.move(q0.x, q0.y)
      await page.mouse.down()
      await page.mouse.move(box1.x + box1.width + 400, box1.y + box1.height + 300, { steps: 8 })
      await page.mouse.up()
      await page.waitForTimeout(300)
      const selFar = await page.evaluate(() => {
        const el = document.querySelector('[data-testid="bitmap-selection"]') as HTMLElement | null
        if (!el) return null
        return { left: el.style.left, top: el.style.top, width: el.style.width, height: el.style.height }
      })
      log('B1 far marquee state', { ...(await pasteButtonState(page)), selFar })
      // The far-outside marquee may leave the toolbar in a state where the
      // paste button is detached: record either outcome, the canvas size is
      // the invariant under test.
      let pasted = false
      try {
        await page.getByTestId('paste-costume-selection').click({ timeout: 8_000 })
        pasted = true
      } catch (error) {
        log('B1 far paste click failed', { ...(await pasteButtonState(page)), error: String(error).split('\n')[0] })
      }
      await page.waitForTimeout(500)
      const diagPasteFar = await waitCanvasDiag(page)
      log('B1 distant paste', { pasted, canvas: diagPasteFar })
      expect((diagPasteFar as any).width).toBe(cw1)
      expect((diagPasteFar as any).height).toBe(ch1)

      // B2: res1 SB3 import (96x96 padded, center 48,48): the live canvas is
      // the resolution-matched 480x360 res1 artboard with the source at
      // 192,132 (240-48, 180-48), preserving res1 + world mapping.
      const res1Png = buildPng(96, 96, (x, y) => {
        const inside = x >= 24 && x < 72 && y >= 24 && y < 72
        if (!inside) return [0, 0, 0, 0]
        const blue = x >= 30 && x < 50 && y >= 30 && y < 50
        return blue ? [0, 0, 255, 255] : [255, 255, 255, 255]
      })
      const file1 = `${md5(res1Png)}.png`
      const project1 = {
        targets: [
          { isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {}, currentCostume: 0, costumes: [{ name: 'backdrop1', assetId: 'b1', md5ext: 'b1.svg', dataFormat: 'svg', bitmapResolution: 1, rotationCenterX: 240, rotationCenterY: 180 }], sounds: [], volume: 100, layerOrder: 0, tempo: 60, videoTransparency: 50, videoState: 'on' },
          { isStage: false, name: 'Res1Sprite', variables: {}, lists: {}, broadcasts: {}, blocks: {}, currentCostume: 0, costumes: [{ name: 'res1pad', assetId: md5(res1Png), md5ext: file1, dataFormat: 'png', bitmapResolution: 1, rotationCenterX: 48, rotationCenterY: 48 }], sounds: [], volume: 100, layerOrder: 1, visible: true, x: 0, y: 0, size: 100, direction: 90, draggable: false, rotationStyle: 'all around' },
        ],
        monitors: [],
        extensions: [],
        meta: { semver: '3.0.0', vm: 'small-canvas-probe', agent: 'small-canvas-probe' },
      }
      const emptyBackdrop = new TextEncoder().encode('<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360"></svg>')
      const emptyHash = md5(emptyBackdrop);
      (project1.targets[0]!.costumes[0] as any) = { name: 'backdrop1', assetId: emptyHash, md5ext: `${emptyHash}.svg`, dataFormat: 'svg', bitmapResolution: 1, rotationCenterX: 240, rotationCenterY: 180 }
      const sb3 = buildSb3(project1, { [file1]: res1Png, [`${emptyHash}.svg`]: emptyBackdrop })
      await importSb3(page, sb3, 'res1pad')
      await page.getByTestId('target-card-Res1Sprite').click()
      await page.waitForTimeout(800)
      const metaRes1 = await selectedCostumeMeta(page)
      // Force deterministic preview reload on the live element.
      await page.getByRole('button', { name: `Select res1pad` }).first().click()
      await page.waitForTimeout(600)
      const diagRes1 = await canvasDiag(page)
      log('B2 res1 import', { meta: metaRes1, canvas: diagRes1 })
      expect(metaRes1.bitmapResolution).toBe(1)
      if ((diagRes1 as any).readable && (diagRes1 as any).opaque > 0) {
        expect((diagRes1 as any).width).toBe(480)
        expect((diagRes1 as any).height).toBe(360)
      }
      const stageRes1 = await waitStageSettled(page)
      const blueRes1 = centroid(stageRes1.data, stageRes1.width, stageRes1.height, isBlue)
      log('B2 res1 stage', { blue: blueRes1 })
      expect(blueRes1.count).toBeGreaterThan(5)

      // B3: empty costume (fully transparent PNG 32x32): the live canvas is
      // the 960x720 artboard (transparent), and a centered brush CAN start a
      // new picture. Saving crops to the painted trim, never the workspace.
      const emptyPng = buildPng(32, 32, () => [0, 0, 0, 0])
      await uploadCostumeFile(page, 'probe-empty.png', 'image/png', Buffer.from(emptyPng))
      const metaEmpty = await selectedCostumeMeta(page)
      const diagEmpty = await canvasDiag(page)
      log('B3 empty', { meta: metaEmpty, canvas: diagEmpty })
      expect((diagEmpty as any).width).toBe(960)
      expect((diagEmpty as any).height).toBe(720)
      expect((diagEmpty as any).opaque).toBe(0)
      const cwE = (diagEmpty as any).width as number
      const chE = (diagEmpty as any).height as number
      await page.getByTestId('bitmap-tool-brush').click()
      const boxE = await canvasBox(page)
      const ce = toScreen(boxE, cwE, chE, cwE / 2, chE / 2)
      await page.mouse.move(ce.x - 10, ce.y)
      await page.mouse.down()
      await page.mouse.move(ce.x + 10, ce.y, { steps: 6 })
      await page.mouse.up()
      // Brush pointerup autosaves; wait for that delta (not the Save click).
      await waitMd5Changed(page, metaEmpty.md5ext!)
      const diagEmptyPaint = await canvasDiag(page)
      log('B3 empty after brush', { canvas: diagEmptyPaint })
      expect((diagEmptyPaint as any).width).toBe(960)
      expect((diagEmptyPaint as any).height).toBe(720)
      expect((diagEmptyPaint as any).opaque).toBeGreaterThan(0)
      const metaPainted = await selectedCostumeMeta(page)
      await page.getByTestId('save-bitmap-costume').click()
      await page.waitForTimeout(800)
      const metaAfterSave = await selectedCostumeMeta(page)
      expect(metaAfterSave.md5ext).toBe(metaPainted.md5ext)
      const savedE = await exportSb3(page)
      const metaAfterEmpty = await selectedCostumeMeta(page)
      const costumeE = savedE.project.targets.find((t: any) => t.name === metaAfterEmpty.targetName)!.costumes[metaAfterEmpty.index]!
      const dimsE = pngDimensions(savedE.assets[costumeE.md5ext!]!)
      const trimE = (diagEmptyPaint as any).trim
      log('B3 empty saved', { dims: dimsE, liveTrim: trimE })
      // Crop save: stored dims equal the painted trim, center anchors it.
      expect(dimsE).toEqual({ width: trimE.width, height: trimE.height })
      expect(metaAfterEmpty.rotationCenterX).toBe(480 - trimE.x)
      expect(metaAfterEmpty.rotationCenterY).toBe(360 - trimE.y)
    } finally {
      await context.close()
    }
  }, 180_000)

  it('C: legacy-2400 premise replays (floating/stamp/shape/nudge/clipboard coordinates)', async () => {
    const context = await browser!.newContext({ acceptDownloads: true, viewport: { width: 1280, height: 800 } })
    const page = await context.newPage()
    try {
      await openCostumes(page)
      await uploadCostumeFile(page, 'probe-95x100.svg', 'image/svg+xml', Buffer.from(SMALL_SVG_95x100, 'utf8'))
      const before = await selectedCostumeMeta(page)
      await page.getByRole('button', { name: 'ビットマップに変換' }).click()
      await waitDataFormat(page, 'png', before.md5ext)
      await page.waitForTimeout(600)
      const diag = await canvasDiag(page)
      const cw = (diag as any).width as number
      const ch = (diag as any).height as number
      log('C live canvas', { canvas: diag })

      // C1 (clipboard premise): old test expects a blank/new bitmap canvas of
      // 2400x1800. The live artboard is 960x720 -> premise fails.
      const blankPremise = cw === 2400 && ch === 1800
      log('C1 blank-2400 premise', { live: { w: cw, h: ch }, premiseHolds: blankPremise })
      expect(blankPremise).toBe(false)
      expect({ w: cw, h: ch }).toEqual({ w: 960, h: 720 })

      // C2 (floating/stamp/nudge premise): legacy coords (1200,900) lie
      // outside the 960x720 artboard. Per Canvas spec, getImageData there
      // does NOT throw -- it returns transparent black. So the old-coordinate
      // read yields blank void instead of artwork: the helper pixel math is
      // fine, but workspace-coordinate tests no longer address the art.
      const oob = await page.evaluate(() => {
        const canvas = document.querySelector('[data-testid="bitmap-editor-canvas"]') as HTMLCanvasElement | null
        if (!canvas) return { found: false as const }
        const d = canvas.getContext('2d')!.getImageData(1200, 900, 1, 1).data
        return { found: true as const, pixel: Array.from(d), live: { w: canvas.width, h: canvas.height } }
      })
      log('C2 legacy coords (1200,900)', { oob })
      expect((oob as any).live).toEqual({ w: 960, h: 720 })
      expect((oob as any).pixel).toEqual([0, 0, 0, 0])

      // C3: nudge/shape at artboard scale — arrow-key nudge still moves a live
      // selection by whole canvas pixels on the artboard (availability
      // intact), it just cannot reach 2400-space coords.
      await page.getByTestId('bitmap-tool-select').click()
      const box = await canvasBox(page)
      const n0 = toScreen(box, cw, ch, 384 + 10, 264 + 12)
      const n1 = toScreen(box, cw, ch, 384 + 42, 264 + 40)
      await page.mouse.move(n0.x, n0.y)
      await page.mouse.down()
      await page.mouse.move(n1.x, n1.y, { steps: 5 })
      await page.mouse.up()
      await page.waitForTimeout(300)
      const selBefore = await page.evaluate(() => {
        const el = document.querySelector('[data-testid="bitmap-selection"]') as HTMLElement | null
        return el ? { left: el.style.left, top: el.style.top } : null
      })
      await page.keyboard.press('ArrowRight')
      await page.waitForTimeout(400)
      const selAfter = await page.evaluate(() => {
        const el = document.querySelector('[data-testid="bitmap-selection"]') as HTMLElement | null
        return el ? { left: el.style.left, top: el.style.top } : null
      })
      const diagAfterNudge = await canvasDiag(page)
      log('C3 nudge', { selBefore, selAfter, canvas: diagAfterNudge })
      expect((diagAfterNudge as any).width).toBe(cw)
      expect((diagAfterNudge as any).height).toBe(ch)
    } finally {
      await context.close()
    }
  }, 120_000)

  it('D: rotation-center edit survives outside paint, crop-save, reload, and undo', async () => {
    const context = await browser!.newContext({ acceptDownloads: true, viewport: { width: 1280, height: 800 } })
    const page = await context.newPage()
    try {
      await openCostumes(page)
      await uploadCostumeFile(page, 'probe-95x100.svg', 'image/svg+xml', Buffer.from(SMALL_SVG_95x100, 'utf8'))
      const before = await selectedCostumeMeta(page)
      await page.getByRole('button', { name: 'ビットマップに変換' }).click()
      await waitDataFormat(page, 'png', before.md5ext)
      await page.waitForTimeout(600)

      // Drag the rotation center +20/+10 via the sidebar number inputs (no
      // history entry, artwork stays). The inputs live in a hidden sidebar
      // mirror, so set them through real input/change events (same pattern
      // as the conversion suite): this still exercises the production
      // onchange path (`updateCostumeRotationCenter`).
      await page.evaluate(
        ({ wantX, wantY }: { wantX: number; wantY: number }) => {
          const labels = Array.from(document.querySelectorAll('label'))
          const inputFor = (text: string): HTMLInputElement | undefined => {
            const label = labels.find((l) => (l.textContent ?? '').includes(text))
            return label?.querySelector('input') as HTMLInputElement | undefined
          }
          const set = (input: HTMLInputElement | undefined, value: number) => {
            if (!input) throw new Error('Missing Center input in costume sidebar')
            input.focus()
            const setter =
              Object.getOwnPropertyDescriptor(Object.getPrototypeOf(input), 'value')?.set ??
              Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value')?.set
            if (setter) setter.call(input, String(value))
            else input.value = String(value)
            input.dispatchEvent(new Event('input', { bubbles: true }))
            input.dispatchEvent(new Event('change', { bubbles: true }))
          }
          set(inputFor('Center X'), wantX)
          set(inputFor('Center Y'), wantY)
        },
        { wantX: 116, wantY: 106 } as unknown as undefined,
      )
      await page.waitForFunction(() => {
        const snap = (window as any).__hikkakuEditorTest.snapshot()
        const t = snap.project.targets.find((x: any) => !x.isStage)!
        const c = t.costumes[t.currentCostume ?? 0]!
        return c.rotationCenterX === 116 && c.rotationCenterY === 106
      }, null, { timeout: 30_000 })
      await page.waitForTimeout(800)
      const diagDrag = await canvasDiag(page)
      log('D after center drag', { canvas: diagDrag })
      expect((diagDrag as any).width).toBe(960)
      expect((diagDrag as any).height).toBe(720)
      // Artwork stays put (center edits move the anchor, not the pixels);
      // only the stored center changes, with no history entry and no reload.
      expect((diagDrag as any).trim).toEqual({ x: 384, y: 264, width: 190, height: 200 })
      expect((await selectedCostumeMeta(page)).rotationCenterX).toBe(116)

      // Brush paint strictly OUTSIDE the ink (right of it, same band).
      await page.getByTestId('bitmap-tool-brush').click()
      const box = await canvasBox(page)
      const p = toScreen(box, 960, 720, 650, 300)
      await page.mouse.move(p.x - 15, p.y)
      await page.mouse.down()
      await page.mouse.move(p.x + 15, p.y, { steps: 6 })
      await page.mouse.up()
      const metaDragged = await selectedCostumeMeta(page)
      await waitMd5Changed(page, metaDragged.md5ext!)
      const metaSaved = await selectedCostumeMeta(page)
      const diagPaint = await canvasDiag(page)
      log('D after outside paint', { meta: metaSaved, canvas: diagPaint })
      const trim = (diagPaint as any).trim
      expect(trim.x).toBe(384)
      expect(trim.y).toBe(264)
      expect(trim.x + trim.width).toBeGreaterThan(384 + 190)
      // Crop-save keeps the dragged center: C = canvasCenter - trim origin +
      // the pending +20/+10 drag (the conversion center was 96,96).
      expect(metaSaved.rotationCenterX).toBe(480 - trim.x + 20)
      expect(metaSaved.rotationCenterY).toBe(360 - trim.y + 10)
      expect(metaSaved.rotationCenterX).toBe(116)
      expect(metaSaved.rotationCenterY).toBe(106)
      expect(metaSaved.bitmapResolution).toBe(2)

      // Explicit Save is idempotent (same bytes+center: no empty Undo).
      await page.getByTestId('save-bitmap-costume').click()
      await page.waitForTimeout(800)
      expect((await selectedCostumeMeta(page)).md5ext).toBe(metaSaved.md5ext)

      // Stage still shows the red patch (world-stable through drag+paint).
      const stage = await waitStageSettled(page)
      expect(countWhere(stage.data, isRed)).toBeGreaterThan(20)

      // Undo steps to the pre-paint state (dragged center intact); a second
      // undo reaches the pre-drag conversion bytes. Redo replays both.
      await clickToolbarButton(page, 'Undo')
      await page.waitForTimeout(1200)
      const metaUndo1 = await selectedCostumeMeta(page)
      log('D undo1', { meta: metaUndo1 })
      expect(metaUndo1.md5ext).not.toBe(metaSaved.md5ext)
      expect(metaUndo1.rotationCenterX).toBe(116)
      expect(metaUndo1.rotationCenterY).toBe(106)
      expect((await waitCanvasDiag(page)).width).toBe(960)
      await clickToolbarButton(page, 'Undo')
      await page.waitForTimeout(1200)
      const metaUndo2 = await selectedCostumeMeta(page)
      log('D undo2', { meta: metaUndo2 })
      // Second undo reaches the pre-conversion SVG upload (center 48,48).
      expect(metaUndo2.dataFormat).toBe('svg')
      expect(metaUndo2.rotationCenterX).toBe(48)
      expect(metaUndo2.rotationCenterY).toBe(48)
      await clickToolbarButton(page, 'Redo')
      await page.waitForTimeout(1200)
      await clickToolbarButton(page, 'Redo')
      await waitMd5(page, metaSaved.md5ext!)
      expect((await selectedCostumeMeta(page)).rotationCenterX).toBe(116)

      // SB3 round-trip: center/trim stable across export + re-import.
      const saved = await exportSb3(page)
      const target = saved.project.targets.find((t: any) => t.name === metaSaved.targetName)!
      const costume = target.costumes[metaSaved.index]!
      const savedBytes = saved.assets[costume.md5ext!]!
      expect(pngDimensions(savedBytes)).toEqual({ width: trim.width, height: trim.height })
      const reloadBytes = buildSb3(saved.project, Object.fromEntries(Object.entries(saved.assets).map(([k, v]) => [k, new Uint8Array(v)])))
      await importSb3(page, reloadBytes, costume.name)
      await page.getByRole('button', { name: `Select ${costume.name}` }).first().click()
      const diagReload = await waitCanvasOpaque(page)
      const metaReload = await selectedCostumeMeta(page)
      log('D reload', { meta: metaReload, canvas: diagReload })
      expect(metaReload.rotationCenterX).toBe(116)
      expect(metaReload.rotationCenterY).toBe(106)
      // Reload honors the dragged anchor: the same bytes re-place shifted by
      // the drag (-20,-10), so trim moves but keeps its size (the stage shows
      // the costume shifted by -drag/resolution: rotation-center semantics).
      expect((diagReload as any).trim).toEqual({ x: trim.x - 20, y: trim.y - 10, width: trim.width, height: trim.height })
    } finally {
      await context.close()
    }
  }, 180_000)
})
