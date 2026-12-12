/**
 * RESEARCH PROBE (temporary / sampling-only / read-only corpus).
 *
 * Purpose: sample-compare real-browser Canvas rendering of the SVG corpus at
 * `packages/editor/public/assets-scratch/images/*.svg` before vs. after
 * - VM `sanitizeSvgText` (`@hikkaku/vm`, persistence boundary), and
 * - editor `sanitizeSvgForDisplay` (`src/features/costumes/svg-sanitize.ts`,
 *   preview boundary),
 * plus the real chained flow `original -> VM -> editor`.
 *
 * What it detects: image disappearance, rasterizer parse/load errors, and
 * major fill/shape loss (painted-pixel ratio collapse or large alpha-mask
 * divergence) on a fixed 240x180 Canvas via `<img>` + blob URL (scripts never
 * execute inside `<img>`; the corpus was pre-scanned and carries no live
 * external/active content besides comments/doctype + benign xmlns).
 *
 * Constraints honoured:
 * - Corpus files are only read, never written.
 * - No product code is modified; this file is the only new file (research).
 * - No `git stash/checkout/reset/restore/clean` is used.
 * - Security posture is NOT weakened: sanitizers are only *called*, never
 *   edited/relaxed; non-localhost network egress from rendering is aborted
 *   and recorded via `page.route`.
 *
 * Method (reproducible):
 * - Sorted `*.svg` list (785 files at time of writing), deterministic stride
 *   sampling: `SAMPLE_N = 60`, index `floor(i * total / SAMPLE_N)`.
 * - Node side: read file (utf-8), `sanitizeSvgText(raw)` for the VM variant.
 * - Browser side (single `page.evaluate` per file): compute
 *   `sanitizeSvgForDisplay(original)` and `sanitizeSvgForDisplay(vmClean)`,
 *   rasterize all four variants to the same 240x180 canvas, compare.
 * - Run: `bun test test/svg-corpus-render-diff-tmp.browser.test.ts`
 *   from `packages/editor` with a working Chrome/Chromium (see
 *   `browser-launcher.ts`; `CHROME_BIN`/`BROWSER` override supported).
 *
 * Verdicts per pipeline (vm / ed / chained), only when the ORIGINAL paints
 * at least `ORIG_PAINTED_MIN` pixels (else too blank to judge):
 * - `parse-error`: raster load failed, DOMParser `parsererror`, or output
 *   collapsed to the blank 1x1 placeholder.
 * - `disappeared`: sanitized painted pixels <= max(10, 2% of original).
 * - `major-loss`: painted-pixel ratio < 50% OR alpha-mask divergence > 30%.
 */

import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { readdirSync, readFileSync, writeFileSync } from 'node:fs'
import { basename, join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { sanitizeSvgText } from '@hikkaku/vm'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const IMAGES_DIR = join(root, 'public', 'assets-scratch', 'images')
const base = 'http://127.0.0.1:4259'

const SAMPLE_N = 120
const CANVAS_W = 240
const CANVAS_H = 180
const ORIG_PAINTED_MIN = 500
const BLANK_PX = 10
const MAJOR_RATIO = 0.5
const MAJOR_ALPHA_DIFF = 0.3

const PLACEHOLDER_SNIPPET = 'width="1" height="1"'

let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page
/** Non-localhost http(s) URLs the render attempted (aborted; corpus should produce none). */
let netHits: string[] = []

type RasterStats = {
  ok: boolean
  parserError: boolean
  naturalWidth: number
  naturalHeight: number
  painted: number
}

type DiffStats = {
  ratio: number | null
  alphaDiff: number | null
  rgbDist: number | null
}

type FileProbe = {
  file: string
  bytes: number
  vmLen: number
  vmPlaceholder: boolean
  editorLen: number | null
  chainedLen: number | null
  editorPlaceholder: boolean | null
  chainedPlaceholder: boolean | null
  orig: RasterStats
  vm: RasterStats
  ed: RasterStats | null
  ch: RasterStats | null
  diffVm: DiffStats | null
  diffEd: DiffStats | null
  diffCh: DiffStats | null
  verdictVm: string[]
  verdictEd: string[]
  verdictCh: string[]
  /** Non-localhost URLs fetched (aborted) during this file's render window. */
  netDelta: string[]
}

function isPlaceholderSvg(s: string): boolean {
  return s.length < 300 && s.includes(PLACEHOLDER_SNIPPET) && /<svg[\s>]/i.test(s)
}

function verdicts(orig: RasterStats, san: RasterStats | null, diff: DiffStats | null, placeholder: boolean | null): string[] {
  const out: string[] = []
  if (!san || !diff) {
    out.push('probe-error')
    return out
  }
  if (!san.ok || san.parserError || placeholder) out.push('parse-error')
  if (orig.ok && !orig.parserError && orig.painted >= ORIG_PAINTED_MIN) {
    if (san.painted <= Math.max(BLANK_PX, orig.painted * 0.02)) out.push('disappeared')
    else if (
      (diff.ratio !== null && diff.ratio < MAJOR_RATIO) ||
      (diff.alphaDiff !== null && diff.alphaDiff > MAJOR_ALPHA_DIFF)
    ) {
      out.push('major-loss')
    }
  } else {
    out.push('orig-blank-or-unparseable')
  }
  return out
}

describe('svg corpus render-diff sampling probe (temporary research only)', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4259', '--strictPort'], {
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
    await page.route('**/*', (route) => {
      const url = route.request().url()
      try {
        const u = new URL(url)
        const local = u.hostname === '127.0.0.1' || u.hostname === 'localhost'
        if ((u.protocol === 'http:' || u.protocol === 'https:') && !local) {
          netHits.push(url)
          void route.abort()
          return
        }
      } catch {}
      void route.continue()
    })
    await page.goto(base)
    // Drop host-page load noise (e.g. the dev shell's own sprite fetches);
    // only corpus renders below are counted in `netHits`.
    netHits = []
  }, 30_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('samples corpus and compares real-browser Canvas rendering before/after sanitizers', async () => {
    const all = readdirSync(IMAGES_DIR)
      .filter((f) => f.endsWith('.svg'))
      .sort()
    expect(all.length).toBeGreaterThan(0)
    const idx = (i: number) => Math.floor((i * all.length) / SAMPLE_N)
    const sample = Array.from({ length: Math.min(SAMPLE_N, all.length) }, (_, i) => all[idx(i)]!)

    // Full-corpus VM string-level scan (Node, no browser): placeholder rate +
    // known allowlist-gap attributes (data-*, enable-background) vs benign
    // style paint that must survive.
    let vmPlaceholderAll = 0
    let paperHas = 0
    let paperDropped = 0
    let enableHas = 0
    let enableDropped = 0
    for (const f of all) {
      const raw = readFileSync(join(IMAGES_DIR, f), 'utf8')
      const clean = sanitizeSvgText(raw)
      if (isPlaceholderSvg(clean)) vmPlaceholderAll += 1
      if (raw.includes('data-paper-data')) {
        paperHas += 1
        if (!clean.includes('data-paper-data')) paperDropped += 1
      }
      if (raw.includes('enable-background')) {
        enableHas += 1
        if (!clean.includes('enable-background')) enableDropped += 1
      }
    }

    const probes: FileProbe[] = []
    for (const f of sample) {
      const raw = readFileSync(join(IMAGES_DIR, f), 'utf8')
      const vmClean = sanitizeSvgText(raw)
      const vmPlaceholder = isPlaceholderSvg(vmClean)
      const netBefore = netHits.length

      const res = await page.evaluate(
        async ({ original, vmText, W, H }: { original: string; vmText: string; W: number; H: number }) => {
          const { sanitizeSvgForDisplay } = await import(/* @vite-ignore */ '/src/features/costumes/svg-sanitize.ts')
          const editorClean = sanitizeSvgForDisplay(original) as string
          const chainedClean = sanitizeSvgForDisplay(vmText) as string
          const isPh = (s: string) =>
            s.length < 300 && s.includes('width="1" height="1"') && /<svg[\s>]/i.test(s)
          const domParses = (s: string) => {
            try {
              const doc = new DOMParser().parseFromString(s, 'image/svg+xml')
              return doc.getElementsByTagName('parsererror').length === 0
            } catch {
              return false
            }
          }
          async function rasterize(svgText: string) {
            let parserError = false
            try {
              const doc = new DOMParser().parseFromString(svgText, 'image/svg+xml')
              parserError = doc.getElementsByTagName('parsererror').length > 0
            } catch {
              parserError = true
            }
            const blob = new Blob([svgText], { type: 'image/svg+xml' })
            const url = URL.createObjectURL(blob)
            try {
              const img = new Image()
              const loaded: { ok: boolean } = await new Promise((resolve) => {
                const t = window.setTimeout(() => resolve({ ok: false }), 8000)
                img.onload = () => {
                  window.clearTimeout(t)
                  resolve({ ok: true })
                }
                img.onerror = () => {
                  window.clearTimeout(t)
                  resolve({ ok: false })
                }
                img.src = url
              })
              if (!loaded.ok) {
                return {
                  raster: { ok: false, parserError, naturalWidth: 0, naturalHeight: 0, painted: 0 },
                  alpha: null as Uint8Array | null,
                  mean: null as { r: number; g: number; b: number } | null,
                }
              }
              const canvas = document.createElement('canvas')
              canvas.width = W
              canvas.height = H
              const ctx = canvas.getContext('2d', { willReadFrequently: true })!
              ctx.clearRect(0, 0, W, H)
              try {
                ctx.drawImage(img, 0, 0, W, H)
              } catch {
                return {
                  raster: { ok: false, parserError, naturalWidth: 0, naturalHeight: 0, painted: 0 },
                  alpha: null,
                  mean: null,
                }
              }
              const d = ctx.getImageData(0, 0, W, H).data
              const alpha = new Uint8Array(W * H)
              let painted = 0
              let sr = 0
              let sg = 0
              let sb = 0
              for (let i = 0; i < W * H; i++) {
                const hit = d[i * 4 + 3]! > 16 ? 1 : 0
                alpha[i] = hit
                if (hit === 1) {
                  painted += 1
                  sr += d[i * 4]!
                  sg += d[i * 4 + 1]!
                  sb += d[i * 4 + 2]!
                }
              }
              return {
                raster: {
                  ok: true,
                  parserError,
                  naturalWidth: img.naturalWidth || 0,
                  naturalHeight: img.naturalHeight || 0,
                  painted,
                },
                alpha,
                mean: painted > 0 ? { r: sr / painted, g: sg / painted, b: sb / painted } : { r: 0, g: 0, b: 0 },
              }
            } finally {
              URL.revokeObjectURL(url)
            }
          }
          function diffOf(
            a: { alpha: Uint8Array | null; mean: { r: number; g: number; b: number } | null },
            b: { alpha: Uint8Array | null; mean: { r: number; g: number; b: number } | null },
            paintedA: number,
            paintedB: number,
          ) {
            if (!a.alpha || !b.alpha || !a.mean || !b.mean) return { ratio: null, alphaDiff: null, rgbDist: null }
            let mis = 0
            for (let i = 0; i < a.alpha.length; i++) if (a.alpha[i] !== b.alpha[i]) mis += 1
            const alphaDiff = mis / a.alpha.length
            const ratio = paintedA > 0 ? paintedB / paintedA : null
            const rgbDist = Math.sqrt(
              (a.mean.r - b.mean.r) ** 2 + (a.mean.g - b.mean.g) ** 2 + (a.mean.b - b.mean.b) ** 2,
            )
            return { ratio, alphaDiff, rgbDist }
          }
          const rOrig = await rasterize(original)
          const rVm = await rasterize(vmText)
          const rEd = await rasterize(editorClean)
          const rCh = await rasterize(chainedClean)
          return {
            editorCleanLen: editorClean.length,
            chainedCleanLen: chainedClean.length,
            editorPlaceholder: isPh(editorClean),
            chainedPlaceholder: isPh(chainedClean),
            editorDomOk: domParses(editorClean),
            chainedDomOk: domParses(chainedClean),
            vmDomOk: domParses(vmText),
            origDomOk: domParses(original),
            orig: rOrig.raster,
            vm: rVm.raster,
            ed: rEd.raster,
            ch: rCh.raster,
            diffVm: diffOf(rOrig, rVm, rOrig.raster.painted, rVm.raster.painted),
            diffEd: diffOf(rOrig, rEd, rOrig.raster.painted, rEd.raster.painted),
            diffCh: diffOf(rOrig, rCh, rOrig.raster.painted, rCh.raster.painted),
          }
        },
        { original: raw, vmText: vmClean, W: CANVAS_W, H: CANVAS_H },
      )

      const probe: FileProbe = {
        file: basename(f),
        bytes: raw.length,
        vmLen: vmClean.length,
        vmPlaceholder,
        editorLen: res.editorCleanLen,
        chainedLen: res.chainedCleanLen,
        editorPlaceholder: res.editorPlaceholder,
        chainedPlaceholder: res.chainedPlaceholder,
        orig: res.orig,
        vm: res.vm,
        ed: res.ed,
        ch: res.ch,
        diffVm: res.diffVm,
        diffEd: res.diffEd,
        diffCh: res.diffCh,
        verdictVm: verdicts(res.orig, res.vm, res.diffVm, vmPlaceholder),
        verdictEd: verdicts(res.orig, res.ed, res.diffEd, res.editorPlaceholder),
        verdictCh: verdicts(res.orig, res.ch, res.diffCh, res.chainedPlaceholder),
        netDelta: netHits.slice(netBefore),
      }
      probes.push(probe)
    }

    const count = (pick: (p: FileProbe) => string[], tag: string) =>
      probes.filter((p) => pick(p).includes(tag)).map((p) => p.file)
    const withNetEgress = probes
      .filter((p) => p.netDelta.length > 0)
      .map((p) => ({ file: p.file, urls: p.netDelta }))
    const summary = {
      sampled: probes.length,
      origUnparseableOrBlank: probes.filter((p) => !p.orig.ok || p.orig.parserError || p.orig.painted < ORIG_PAINTED_MIN).length,
      filesWithNetEgressDuringRender: withNetEgress,
      vm: {
        parseError: count((p) => p.verdictVm, 'parse-error'),
        disappeared: count((p) => p.verdictVm, 'disappeared'),
        majorLoss: count((p) => p.verdictVm, 'major-loss'),
      },
      editor: {
        parseError: count((p) => p.verdictEd, 'parse-error'),
        disappeared: count((p) => p.verdictEd, 'disappeared'),
        majorLoss: count((p) => p.verdictEd, 'major-loss'),
      },
      chained: {
        parseError: count((p) => p.verdictCh, 'parse-error'),
        disappeared: count((p) => p.verdictCh, 'disappeared'),
        majorLoss: count((p) => p.verdictCh, 'major-loss'),
      },
    }

    const report = {
      generatedAt: new Date().toISOString(),      method: {
        corpusDir: 'packages/editor/public/assets-scratch/images',
        corpusSvgTotal: all.length,
        sampling: `sorted Lexicographic stride, SAMPLE_N=${SAMPLE_N}, index=floor(i*total/N)`,
        sampleFiles: sample,
        canvas: `${CANVAS_W}x${CANVAS_H} stretched drawImage, alpha>16 counts as painted`,
        thresholds: { ORIG_PAINTED_MIN, BLANK_PX, MAJOR_RATIO, MAJOR_ALPHA_DIFF },
        pipelines: ['vm=sanitizeSvgText(original)', 'editor=sanitizeSvgForDisplay(original)', 'chained=sanitizeSvgForDisplay(sanitizeSvgText(original))'],
      },
      fullCorpusVmStringScan: {
        total: all.length,
        vmPlaceholder: vmPlaceholderAll,
        dataPaperData: { withAttr: paperHas, droppedByVm: paperDropped },
        enableBackground: { withAttr: enableHas, droppedByVm: enableDropped },
      },
      nonLocalhostNetAttemptsAborted: netHits,
      summary: {
        ...summary,
        vm: Object.fromEntries(Object.entries(summary.vm).map(([k, v]) => [k, { count: (v as string[]).length, files: v }])),
        editor: Object.fromEntries(Object.entries(summary.editor).map(([k, v]) => [k, { count: (v as string[]).length, files: v }])),
        chained: Object.fromEntries(Object.entries(summary.chained).map(([k, v]) => [k, { count: (v as string[]).length, files: v }])),
      },
      perFile: probes,
    }

    let reportPath = '(write failed; see console JSON above)'
    try {
      reportPath = `/tmp/svg-corpus-render-diff-${Date.now()}.json`
      writeFileSync(reportPath, JSON.stringify(report, null, 1))
    } catch {
      // Console output below remains the primary reproducible report.
    }
    console.log(`[corpus-render-diff] corpus=${all.length} sampled=${probes.length} canvas=${CANVAS_W}x${CANVAS_H}`)
    console.log(`[corpus-render-diff] full-corpus VM strings: placeholder=${vmPlaceholderAll}/${all.length} data-paper-data dropped ${paperDropped}/${paperHas} enable-background dropped ${enableDropped}/${enableHas}`)
    console.log(`[corpus-render-diff] summary=${JSON.stringify(summary)}`)
    const margins = (
      pick: (p: FileProbe) => DiffStats | null,
    ) => {
      let maxAlpha = 0
      let minRatio = Infinity
      let maxRgb = 0
      for (const p of probes) {
        const d = pick(p)
        if (!d || d.alphaDiff === null || d.ratio === null || d.rgbDist === null) continue
        if (d.alphaDiff > maxAlpha) maxAlpha = d.alphaDiff
        if (d.ratio < minRatio) minRatio = d.ratio
        if (d.rgbDist > maxRgb) maxRgb = d.rgbDist
      }
      return { maxAlphaDiff: maxAlpha, minPaintRatio: minRatio === Infinity ? null : minRatio, maxRgbDist: maxRgb }
    }
    console.log(`[corpus-render-diff] margins vm=${JSON.stringify(margins((p) => p.diffVm))} editor=${JSON.stringify(margins((p) => p.diffEd))} chained=${JSON.stringify(margins((p) => p.diffCh))}`)
    const worst = probes
      .filter((p) => p.verdictVm.length > 0 || p.verdictEd.length > 0 || p.verdictCh.length > 0)
      .slice(0, 25)
      .map((p) => ({
        file: p.file,
        origPainted: p.orig.painted,
        vmPainted: p.vm.painted,
        edPainted: p.ed?.painted ?? null,
        chPainted: p.ch?.painted ?? null,
        ratioVm: p.diffVm?.ratio,
        ratioEd: p.diffEd?.ratio,
        ratioCh: p.diffCh?.ratio,
        alphaVm: p.diffVm?.alphaDiff,
        alphaEd: p.diffEd?.alphaDiff,
        alphaCh: p.diffCh?.alphaDiff,
        verdictVm: p.verdictVm,
        verdictEd: p.verdictEd,
        verdictCh: p.verdictCh,
      }))
    console.log(`[corpus-render-diff] flagged(first25)=${JSON.stringify(worst, null, 1)}`)
    console.log(`[corpus-render-diff] non-localhost net attempts (aborted, expect []): ${JSON.stringify(netHits)}`)
    console.log(`[corpus-render-diff] per-file net egress during render windows: ${JSON.stringify(withNetEgress)}`)
    console.log(`[corpus-render-diff] full JSON report: ${reportPath}`)

    // Harness sanity only: the probe reports differences, it does not gate on
    // zero visual diff. Fail only if the harness itself could not render.
    const origOk = probes.filter((p) => p.orig.ok && !p.orig.parserError && p.orig.painted >= ORIG_PAINTED_MIN).length
    expect(origOk).toBeGreaterThan(Math.floor(probes.length / 2))
  }, 300_000)
})
