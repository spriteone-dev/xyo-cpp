import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

// NEW probe only (no source changes): helper `compositeFloatingPatch` vs real
// Canvas `drawImage` across alpha 1..255 + double-stamp accumulation.
const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4232'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

describe('floating semi-over-semi: helper vs real drawImage range probe', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4232', '--strictPort'], {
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
    page = await browser.newPage()
    await page.goto(base)
  }, 30_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('sweeps alpha 1..255 semi-over-opaque/semi and double-stamp vs drawImage', async () => {
    const result = await page.evaluate(async () => {
      const { compositeFloatingPatch } = await import(
        /* @vite-ignore */ '/src/features/costumes/bitmap-floating.ts'
      )
      const helper = (s: number[], d: number[]): number[] => {
        const out = compositeFloatingPatch(
          { width: 1, height: 1, data: new Uint8ClampedArray(d) },
          { width: 1, height: 1, data: new Uint8ClampedArray(s) },
          0,
          0,
        )
        return Array.from(out.image.data)
      }
      // Reused 1x1 canvases: putImageData bytes in, drawImage composite, read back.
      const baseCanvas = document.createElement('canvas')
      baseCanvas.width = 1
      baseCanvas.height = 1
      document.body.appendChild(baseCanvas)
      const patchCanvas = document.createElement('canvas')
      patchCanvas.width = 1
      patchCanvas.height = 1
      document.body.appendChild(patchCanvas)
      try {
        const baseCtx = baseCanvas.getContext('2d')!
        const patchCtx = patchCanvas.getContext('2d')!
        const native = (s: number[], d: number[]): number[] => {
          baseCtx.clearRect(0, 0, 1, 1)
          patchCtx.clearRect(0, 0, 1, 1)
          baseCtx.putImageData(new ImageData(new Uint8ClampedArray(d), 1, 1), 0, 0)
          patchCtx.putImageData(new ImageData(new Uint8ClampedArray(s), 1, 1), 0, 0)
          baseCtx.drawImage(patchCanvas, 0, 0)
          return Array.from(baseCtx.getImageData(0, 0, 1, 1).data)
        }
        const stat = (diffs: number[]) => {
          const sorted = [...diffs].sort((a, b) => a - b)
          return {
            n: diffs.length,
            max: sorted[sorted.length - 1] ?? 0,
            p99: sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * 0.99))] ?? 0,
            mean: diffs.reduce((a, b) => a + b, 0) / Math.max(1, diffs.length),
            over2: diffs.filter((v) => v > 2).length,
          }
        }
        // Sweep A: semi gray-red over opaque white (sRGB fixed, sA 1..255).
        const diffsA: number[] = []
        let worstA: Record<string, unknown> | null = null
        for (let sA = 1; sA <= 255; sA += 1) {
          const s = [200, 100, 50, sA]
          const d = [255, 255, 255, 255]
          const h = helper(s, d)
          const n = native(s, d)
          const m = Math.max(...h.map((v, i) => Math.abs(v - n[i]!)))
          diffsA.push(m)
          if (!worstA || m > (worstA.m as number)) worstA = { sA, helper: h, native: n, m }
        }
        // Sweep B: semi-over-semi (s red varying alpha over semi blue fixed a=128).
        const diffsB: number[] = []
        let worstB: Record<string, unknown> | null = null
        for (let sA = 1; sA <= 255; sA += 1) {
          const s = [255, 0, 0, sA]
          const d = [0, 0, 255, 128]
          const h = helper(s, d)
          const n = native(s, d)
          const m = Math.max(...h.map((v, i) => Math.abs(v - n[i]!)))
          diffsB.push(m)
          if (!worstB || m > (worstB.m as number)) worstB = { sA, helper: h, native: n, m }
        }
        // Sweep C: fixed semi source over varying dest alpha (dA 1..255).
        const diffsC: number[] = []
        let worstC: Record<string, unknown> | null = null
        for (let dA = 1; dA <= 255; dA += 1) {
          const s = [10, 20, 30, 128]
          const d = [0, 255, 0, dA]
          const h = helper(s, d)
          const n = native(s, d)
          const m = Math.max(...h.map((v, i) => Math.abs(v - n[i]!)))
          diffsC.push(m)
          if (!worstC || m > (worstC.m as number)) worstC = { dA, helper: h, native: n, m }
        }
        // Sweep D: full 2D grid sA/dA 0..255 for red-over-blue (65536 samples).
        // This is the exhaustive semi-over-semi range comparison.
        // Note: alpha-0 pixels carry invisible RGB; Canvas normalizes it via
        // premultiplication (e.g. [0,0,255,0] -> [0,0,0,0]) while the helper
        // preserves bytes verbatim. At sA/dA<=2 the straight-byte RGB gap can
        // exceed 100, but both sides stay ~transparent, so weight by
        // premultiplied (perceptual) error too.
        const premul = (p: number[]): number[] => [
          Math.round((p[0]! * p[3]!) / 255),
          Math.round((p[1]! * p[3]!) / 255),
          Math.round((p[2]! * p[3]!) / 255),
          p[3]!,
        ]
        const diffsD: number[] = []
        let worstD: Record<string, unknown> | null = null
        const diffsDVis: number[] = []
        let worstDVis: Record<string, unknown> | null = null
        const diffsDPremul: number[] = []
        let worstDPremul: Record<string, unknown> | null = null
        const diffsDVis16: number[] = []
        let worstDVis16: Record<string, unknown> | null = null
        for (let sA = 0; sA <= 255; sA += 1) {
          for (let dA = 0; dA <= 255; dA += 1) {
            const s = [255, 0, 0, sA]
            const d = [0, 0, 255, dA]
            const h = helper(s, d)
            const n = native(s, d)
            const m = Math.max(...h.map((v, i) => Math.abs(v - n[i]!)))
            diffsD.push(m)
            if (!worstD || m > (worstD.m as number)) worstD = { sA, dA, helper: h, native: n, m }
            const hp = premul(h)
            const np = premul(n)
            const mp = Math.max(...hp.map((v, i) => Math.abs(v - np[i]!)))
            diffsDPremul.push(mp)
            if (!worstDPremul || mp > (worstDPremul.m as number))
              worstDPremul = { sA, dA, helper: h, native: n, helperPremul: hp, nativePremul: np, m: mp }
            if (sA >= 1 && dA >= 1) {
              diffsDVis.push(m)
              if (!worstDVis || m > (worstDVis.m as number))
                worstDVis = { sA, dA, helper: h, native: n, m }
            }
            if (Math.max(h[3]!, n[3]!) >= 16) {
              diffsDVis16.push(m)
              if (!worstDVis16 || m > (worstDVis16.m as number))
                worstDVis16 = { sA, dA, helper: h, native: n, m }
            }
          }
        }
        // Low-alpha over transparent: RGB preservation gap.
        const lowS = [200, 100, 50, 1]
        const lowHelper = helper(lowS, [0, 0, 0, 0])
        const lowNative = native(lowS, [0, 0, 0, 0])
        // Double-stamp accumulation at same dest (Alt-duplicate twice):
        // helper-twice vs canvas-drawImage-twice, both starting from white.
        const dupSrc: number[] = [10, 20, 30, 128]
        const dupBase: number[] = [255, 255, 255, 255]
        const helperOnce = helper(dupSrc, dupBase)
        const helperTwice = helper(dupSrc, helperOnce)
        baseCtx.putImageData(new ImageData(new Uint8ClampedArray(dupBase), 1, 1), 0, 0)
        patchCtx.putImageData(new ImageData(new Uint8ClampedArray(dupSrc), 1, 1), 0, 0)
        baseCtx.drawImage(patchCanvas, 0, 0)
        const nativeOnce = Array.from(baseCtx.getImageData(0, 0, 1, 1).data)
        baseCtx.drawImage(patchCanvas, 0, 0)
        const nativeTwice = Array.from(baseCtx.getImageData(0, 0, 1, 1).data)
        const driftHelper = Math.max(...helperTwice.map((v, i) => Math.abs(v - helperOnce[i]!)))
        const driftNative = Math.max(...nativeTwice.map((v, i) => Math.abs(v - nativeOnce[i]!)))
        const helperVsNativeTwice = Math.max(...helperTwice.map((v, i) => Math.abs(v - nativeTwice[i]!)))
        return {
          statA: stat(diffsA),
          statB: stat(diffsB),
          statC: stat(diffsC),
          statD: stat(diffsD),
          statDVis: stat(diffsDVis),
          statDPremul: stat(diffsDPremul),
          statDVis16: stat(diffsDVis16),
          worstA,
          worstB,
          worstC,
          worstD,
          worstDVis,
          worstDPremul,
          worstDVis16,
          lowHelper,
          lowNative,
          helperOnce,
          helperTwice,
          nativeOnce,
          nativeTwice,
          driftHelper,
          driftNative,
          helperVsNativeTwice,
        }
      } finally {
        baseCanvas.remove()
        patchCanvas.remove()
      }
    })
    console.log(
      `[canvas-probe] A(semi-over-opaque)=${JSON.stringify(result.statA)} worst=${JSON.stringify(result.worstA)}`,
    )
    console.log(
      `[canvas-probe] B(semi-over-semi sA sweep)=${JSON.stringify(result.statB)} worst=${JSON.stringify(result.worstB)}`,
    )
    console.log(
      `[canvas-probe] C(semi-over-varying-dA)=${JSON.stringify(result.statC)} worst=${JSON.stringify(result.worstC)}`,
    )
    console.log(
      `[canvas-probe] D(full-grid red-over-blue 65536)=${JSON.stringify(result.statD)} worst=${JSON.stringify(result.worstD)}`,
    )
    console.log(
      `[canvas-probe] Dvis(sA>=1&&dA>=1)=${JSON.stringify(result.statDVis)} worst=${JSON.stringify(result.worstDVis)}`,
    )
    console.log(
      `[canvas-probe] Dpremul(perceptual 65536)=${JSON.stringify(result.statDPremul)} worst=${JSON.stringify(result.worstDPremul)}`,
    )
    console.log(
      `[canvas-probe] Dvis16(outA>=16)=${JSON.stringify(result.statDVis16)} worst=${JSON.stringify(result.worstDVis16)}`,
    )
    console.log(
      `[canvas-probe] lowAlphaOverTransparent helper=${result.lowHelper} native=${result.lowNative}`,
    )
    console.log(
      `[canvas-probe] doubleStamp helperOnce=${result.helperOnce} helperTwice=${result.helperTwice} nativeOnce=${result.nativeOnce} nativeTwice=${result.nativeTwice} driftH=${result.driftHelper} driftN=${result.driftNative} helperTwice-vs-nativeTwice=${result.helperVsNativeTwice}`,
    )
    // Quality gates: semi-over-opaque must stay within the long-standing ±2
    // premultiplication tolerance; semi-over-semi likewise on straight bytes
    // for the practical sweeps. The exhaustive grid is gated on perceptual
    // (premultiplied) error because straight RGB at alpha<=16 is invisible
    // by construction (e.g. 240-vs-255 at a=15 premultiplies to the same 15).
    // Double-stamp drift must be huge (proves chaining previews is
    // destructive and sessions must use committed).
    expect(result.statA.max).toBeLessThanOrEqual(2)
    expect(result.statB.max).toBeLessThanOrEqual(3)
    expect(result.statC.max).toBeLessThanOrEqual(3)
    expect(result.statDPremul.max).toBeLessThanOrEqual(2)
    expect(result.driftHelper).toBeGreaterThan(10)
    expect(result.driftNative).toBeGreaterThan(10)
  }, 120_000)
})
