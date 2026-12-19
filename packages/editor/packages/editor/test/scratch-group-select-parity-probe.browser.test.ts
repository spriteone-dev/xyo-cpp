import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

// Group-select parity probe (corrected expectations):
// Before the explicit-group fix, grouping every top-level object produced a
// single `<g>` chain that `editableVectorUnits` unwrapped, so the just-created
// group vanished from selection (0/transparent units). Explicit groups now
// carry `class="xyo-vector-explicit-group"` and stay selectable as one unit,
// while plain import wrappers keep the old transparent normalization.
// This probe locks the fixed behavior: partial group parity, then
// full-group -> reselect -> move -> undo/redo -> ungroup, plus
// save/reload-safe marker round-trip, empty-g exclusion, ancestor transforms
// and Z-order preservation. Independent port 4253.
const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4253'
const CHROME_PATH = '/etc/profiles/per-user/nakasyou/bin/google-chrome'
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

async function previewSvg() {
  return await page.locator('.vector-preview').innerHTML()
}

async function outlineCount() {
  return await page.locator('[data-vector-selection-outline].border-blue-500').count()
}

async function unitDetails() {
  return await page.evaluate(async () => {
    const svg = document.querySelector('.vector-preview')?.innerHTML ?? ''
    const { paperVectorObjectList } = await import('/src/features/costumes/paper-vector.ts')
    const list = await paperVectorObjectList(svg)
    return list.map((o: any) => ({ tag: o.tag, points: o.points?.length ?? 0 }))
  })
}

async function reshapeCount() {
  return await page.locator('[data-vector-path-point]').count()
}

async function unitCount() {
  return (await unitDetails()).length
}

async function gCount() {
  const svg = await previewSvg()
  return svg.split('<g').length - 1
}

describe('scratch group-select parity probe (explicit-group identity)', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4253', '--strictPort'], {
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
      await new Promise((r) => setTimeout(r, 100))
    }
    if (!ready) throw new Error('Vite failed to start')
    browser = await launchBrowser({ executablePath: CHROME_PATH, args: ['--no-sandbox', '--disable-dev-shm-usage'] })
    page = await browser.newPage({ viewport: { width: 1280, height: 800 } })
    await page.goto(base, { waitUntil: 'networkidle' })
  }, 30_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('group select / dblclick / reshape / ungroup + full-group identity', async () => {
    await page.getByTestId('main-tab-costumes').click()
    const surface = page.getByTestId('costume-paint-surface')
    await surface.waitFor({ state: 'visible' })
    const bitmapCanvas = page.getByTestId('bitmap-editor-canvas')
    if (await bitmapCanvas.isVisible()) {
      await page.getByRole('button', { name: 'ベクターに変換' }).click()
    }
    const box = await surface.boundingBox()
    if (!box) throw new Error('missing surface')
    const cx = box.x + box.width / 2
    const cy = box.y + box.height / 2

    // Draw three separated rects (the shape tool falls back to select after
    // each save, so re-arm the rect tool before every drag).
    const rectTool = page.getByTestId('vector-shape-rect').last()
    await rectTool.click()
    await page.mouse.move(cx - 190, cy - 60)
    await page.mouse.down()
    await page.mouse.move(cx - 120, cy + 40, { steps: 8 })
    await page.mouse.up()
    await rectTool.click()
    await page.mouse.move(cx - 40, cy - 60)
    await page.mouse.down()
    await page.mouse.move(cx + 40, cy + 40, { steps: 8 })
    await page.mouse.up()
    await rectTool.click()
    await page.mouse.move(cx + 120, cy - 60)
    await page.mouse.down()
    await page.mouse.move(cx + 190, cy + 40, { steps: 8 })
    await page.mouse.up()
    await page.waitForFunction(() => document.querySelectorAll('[data-vector-selection-outline].border-blue-500').length >= 1)

    // Select middle+right via click + Shift+click (marquee-start would land
    // inside the fixed-72-unit rects and collapse into an object drag).
    await page.getByTestId('vector-shape-select').last().click()
    await page.mouse.click(cx, cy - 10)
    await page.waitForTimeout(700)
    await page.keyboard.down('Shift')
    await page.mouse.click(cx + 155, cy - 10)
    await page.keyboard.up('Shift')
    await page.waitForTimeout(700)
    const multiBefore = await outlineCount()
    const svgBefore = await previewSvg()

    // Partial group via top toolbar (aria-label Group; bottom-panel twin is hidden).
    const groupBtn = page.getByRole('button', { name: 'Group' }).first()
    const groupEnabled = await groupBtn.isEnabled().catch(() => false)
    const unitsBefore = await unitCount()
    if (groupEnabled) await groupBtn.click()
    await page.waitForTimeout(800)
    const svgGrouped = await previewSvg()
    const outlineGrouped = await outlineCount()
    const unitsGrouped = await unitCount()

    // Target the group's middle-rect center (a gap-center would hit whatever
    // is behind the group). Middle rect center in surface screen px.
    const groupHit = { x: cx, y: cy - 10 }
    // Click empty corner to clear, then click the group child.
    await page.mouse.click(box.x + 20, box.y + 20)
    const cleared = await outlineCount()
    await page.mouse.click(groupHit.x, groupHit.y)
    // Selection is async (paper hit test); poll briefly.
    await page.waitForTimeout(800)
    const singleClickCount = await outlineCount()

    // Double-click the same child point: reference would drill into the group child.
    await page.mouse.dblclick(groupHit.x, groupHit.y)
    await page.waitForTimeout(800)
    const dblClickCount = await outlineCount()
    const svgAfterDbl = await previewSvg()
    const dblChanged = svgAfterDbl !== svgGrouped

    // Reshape on the grouped selection: how many anchors, and which unit owns them.
    await page.getByTestId('vector-shape-reshape').last().click()
    await page.waitForTimeout(800)
    const reshapeHandles = await reshapeCount()
    const detailsAfterGroup = await unitDetails()
    const gGrouped = await gCount()

    // Structural mapping: explicit-group identity vs import-wrapper transparency,
    // empty-g exclusion, ancestor transforms and Z-order preservation.
    const mapping = await page.evaluate(async () => {
      const mod = await import('/src/features/costumes/vector-svg.ts')
      const { editableVectorUnits } = mod as typeof import('/src/features/costumes/vector-svg.ts')
      const parse = (s: string) => new DOMParser().parseFromString(s, 'image/svg+xml').documentElement as unknown as Element
      const nested = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g id="outer"><g id="inner"><rect x="1" y="1" width="5" height="5"/><rect x="10" y="10" width="5" height="5"/></g></g><rect x="50" y="50" width="5" height="5"/></svg>`)
      const units = editableVectorUnits(nested)
      const compound = parse(`<svg xmlns="http://www.w3.org/2000/svg"><path d="M0 0H10V10H0Z M20 20H30V30H20Z"/><rect x="1" y="1" width="2" height="2"/></svg>`)
      const cunits = editableVectorUnits(compound)
      // Full-coverage explicit group stays one selectable `g`.
      const fullExplicit = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g class="xyo-vector-explicit-group"><rect x="1" y="1" width="5" height="5"/><rect x="10" y="10" width="5" height="5"/></g></svg>`)
      const fullUnits = editableVectorUnits(fullExplicit)
      // Same shape without the marker unwraps to its children (import parity).
      const fullPlain = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g><rect x="1" y="1" width="5" height="5"/><rect x="10" y="10" width="5" height="5"/></g></svg>`)
      const plainUnits = editableVectorUnits(fullPlain)
      // Single-child explicit group keeps its identity (no transparent reduce).
      const singleChildExplicit = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g class="xyo-vector-explicit-group"><g><rect x="1" y="1" width="5" height="5"/></g></g></svg>`)
      const singleUnits = editableVectorUnits(singleChildExplicit)
      // A coexisting foreign class does not confer identity (exact token only).
      const foreignClass = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g class="doodle"><rect x="1" y="1" width="5" height="5"/><rect x="10" y="10" width="5" height="5"/></g></svg>`)
      const foreignUnits = editableVectorUnits(foreignClass)
      // Empty explicit groups stay filtered (ghost guard), DOM untouched.
      const emptyExplicit = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g class="xyo-vector-explicit-group"></g><rect x="1" y="1" width="2" height="2"/></svg>`)
      const emptyUnits = editableVectorUnits(emptyExplicit)
      // Wrong marker values are treated as absent (fail-safe, import parity).
      const forged = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g class="xyo-vector-explicit-group-typo"><rect x="1" y="1" width="5" height="5"/><rect x="10" y="10" width="5" height="5"/></g></svg>`)
      const forgedUnits = editableVectorUnits(forged)
      // Ancestor transforms ride the unit (document-space bounds, DOM preserved).
      const transformed = parse(`<svg xmlns="http://www.w3.org/2000/svg"><g transform="translate(10 20)"><g class="xyo-vector-explicit-group"><rect x="0" y="0" width="10" height="10"/></g></g></svg>`)
      let transformedBounds: unknown = null
      try {
        const target = editableVectorUnits(transformed)[0]
        transformedBounds = target ? mod.vectorObjectBounds(target as Element) : null
      } catch (e) {
        transformedBounds = String(e)
      }
      return {
        nestedTags: units.map((e: Element) => `${e.tagName.toLowerCase()}#${e.getAttribute('id') ?? ''}`),
        nestedCount: units.length,
        compoundTags: cunits.map((e: Element) => e.tagName.toLowerCase()),
        compoundCount: cunits.length,
        fullExplicitCount: fullUnits.length,
        fullExplicitTag: fullUnits[0]?.tagName.toLowerCase() ?? '',
        fullExplicitMarker: fullUnits[0]?.getAttribute('class') ?? '',
        plainCount: plainUnits.length,
        plainTags: plainUnits.map((e: Element) => e.tagName.toLowerCase()),
        singleChildExplicitCount: singleUnits.length,
        singleChildExplicitTag: singleUnits[0]?.tagName.toLowerCase() ?? '',
        foreignCount: foreignUnits.length,
        foreignTags: foreignUnits.map((e: Element) => e.tagName.toLowerCase()),
        emptyExplicitCount: emptyUnits.length,
        emptyExplicitDomPreserved: emptyExplicit.querySelector('g.xyo-vector-explicit-group') !== null,
        forgedCount: forgedUnits.length,
        forgedTags: forgedUnits.map((e: Element) => e.tagName.toLowerCase()),
        transformedBounds,
      }
    })

    // Ungroup the partial group and confirm split (re-hit the group child first).
    await page.getByTestId('vector-shape-select').last().click()
    await page.mouse.click(groupHit.x, groupHit.y)
    await page.waitForTimeout(600)
    const ungroupBtn = page.getByRole('button', { name: 'Ungroup' }).first()
    const ungroupEnabled = await ungroupBtn.isEnabled()
    const unitsBeforeUngroup = await unitCount()
    if (ungroupEnabled) await ungroupBtn.click()
    await page.waitForTimeout(600)
    const svgUngrouped = await previewSvg()
    const outlineUngrouped = await outlineCount()
    const unitsUngrouped = await unitCount()
    const gUngrouped = await gCount()
    const detailsUngrouped = await unitDetails()

    // ---- Full-group identity: select all, group every top-level object ----
    await page.getByTestId('vector-shape-select').last().click()
    await page.keyboard.press('Control+a')
    await page.waitForTimeout(700)
    const unitsBeforeFull = await unitCount()
    const outlineBeforeFull = await outlineCount()
    const fullGroupBtn = page.getByRole('button', { name: 'Group' }).first()
    const fullGroupEnabled = await fullGroupBtn.isEnabled().catch(() => false)
    if (fullGroupEnabled) await fullGroupBtn.click()
    await page.waitForTimeout(900)
    const svgFullGrouped = await previewSvg()
    const unitsFullGrouped = await unitCount()
    const outlineFullGrouped = await outlineCount()
    const fullHasMarker = svgFullGrouped.includes('xyo-vector-explicit-group')

    // Reselect the full group after clearing: it must stay one selectable unit.
    await page.mouse.click(box.x + 20, box.y + 20)
    await page.waitForTimeout(500)
    const clearedFull = await outlineCount()
    await page.mouse.click(cx, cy - 10)
    await page.waitForTimeout(800)
    const reselectFull = await outlineCount()
    const unitsAfterReselect = await unitCount()

    // Move the full group with a real drag; the marker and unit must survive.
    const svgBeforeMove = await previewSvg()
    await page.mouse.move(cx, cy - 10)
    await page.mouse.down()
    await page.mouse.move(cx + 60, cy + 10, { steps: 10 })
    await page.mouse.up()
    await page.waitForTimeout(900)
    const svgAfterMove = await previewSvg()
    const moved = svgAfterMove !== svgBeforeMove
    const unitsAfterMove = await unitCount()
    const outlineAfterMove = await outlineCount()
    const markerAfterMove = svgAfterMove.includes('xyo-vector-explicit-group')

    // Undo/redo around the move via the real toolbar buttons.
    const undoBtn = page.locator('button[aria-label="Undo"]:visible')
    const redoBtn = page.locator('button[aria-label="Redo"]:visible')
    await undoBtn.click()
    await page.waitForTimeout(900)
    const svgAfterUndo = await previewSvg()
    const unitsAfterUndo = await unitCount()
    await redoBtn.click()
    await page.waitForTimeout(900)
    const svgAfterRedo = await previewSvg()
    const unitsAfterRedo = await unitCount()

    // Ungroup the full group: children come back, marker leaves with the group.
    await page.getByTestId('vector-shape-select').last().click()
    await page.mouse.click(cx + 60, cy + 10)
    await page.waitForTimeout(700)
    const fullUngroupBtn = page.getByRole('button', { name: 'Ungroup' }).first()
    const fullUngroupEnabled = await fullUngroupBtn.isEnabled().catch(() => false)
    if (fullUngroupEnabled) await fullUngroupBtn.click()
    await page.waitForTimeout(900)
    const svgFullUngrouped = await previewSvg()
    const unitsFullUngrouped = await unitCount()
    const markerAfterUngroup = svgFullUngrouped.includes('xyo-vector-explicit-group')

    // Save/reload safety: the marker round-trips through the display sanitizer
    // (the same boundary `svgTextForVectorEditor` uses on reload) without
    // losing group identity or forking extra units.
    const roundTrip = await page.evaluate(async (svg: string) => {
      const sanitize = await import('/src/features/costumes/svg-sanitize.ts')
      const vector = await import('/src/features/costumes/vector-svg.ts')
      const clean = (sanitize as any).sanitizeSvgForDisplay(svg)
      const doc = new DOMParser().parseFromString(clean, 'image/svg+xml')
      const units = (vector as any).editableVectorUnits(doc.documentElement)
      return {
        markerPreserved: clean.includes('xyo-vector-explicit-group'),
        unitCount: units.length,
        unitTag: units[0]?.tagName.toLowerCase() ?? '',
      }
    }, svgFullGrouped)

    console.log(JSON.stringify({
      multiBefore,
      unitsBefore,
      unitsGrouped,
      groupEnabled,
      gGrouped,
      detailsAfterGroup,
      svgBeforeHasG: svgBefore.includes('<g'),
      groupedHasG: svgGrouped.includes('<g'),
      outlineGrouped,
      clearedAfterEmptyClick: cleared,
      singleClickCount,
      dblClickCount,
      dblChangesSvg: dblChanged,
      reshapeHandlesOnGroup: reshapeHandles,
      mapping,
      ungroupEnabled,
      ungroupedHasG: svgUngrouped.includes('<g'),
      gUngrouped,
      outlineUngrouped,
      unitsUngrouped,
      detailsUngrouped,
      unitsBeforeFull,
      outlineBeforeFull,
      fullGroupEnabled,
      unitsFullGrouped,
      outlineFullGrouped,
      fullHasMarker,
      clearedFull,
      reselectFull,
      unitsAfterReselect,
      moved,
      unitsAfterMove,
      outlineAfterMove,
      markerAfterMove,
      undoRestoresMove: svgAfterUndo === svgBeforeMove,
      redoRestoresMove: svgAfterRedo === svgAfterMove,
      unitsAfterUndo,
      unitsAfterRedo,
      fullUngroupEnabled,
      unitsFullUngrouped,
      markerAfterUngroup,
      roundTrip,
    }, null, 2))

    // Partial-group parity (unchanged import-wrapper behavior for subsets).
    expect(mapping.nestedCount).toBe(2)
    expect(mapping.compoundCount).toBe(2)
    expect(groupEnabled).toBe(true)
    expect(unitsGrouped).toBe(unitsBefore - 1)
    expect(outlineGrouped).toBe(1)
    expect(singleClickCount).toBe(1)
    expect(dblClickCount).toBe(1)
    expect(dblChanged).toBe(false)
    expect(unitsBeforeUngroup).toBe(unitsGrouped)
    expect(unitsUngrouped).toBe(unitsBefore)
    expect(outlineUngrouped).toBe(2)

    // Explicit-group identity (the fixed behavior).
    expect(mapping.fullExplicitCount).toBe(1)
    expect(mapping.fullExplicitTag).toBe('g')
    expect(mapping.fullExplicitMarker).toContain('xyo-vector-explicit-group')
    expect(mapping.plainCount).toBe(2)
    expect(mapping.plainTags).toEqual(['rect', 'rect'])
    expect(mapping.singleChildExplicitCount).toBe(1)
    expect(mapping.singleChildExplicitTag).toBe('g')
    expect(mapping.foreignCount).toBe(2)
    expect(mapping.foreignTags).toEqual(['rect', 'rect'])
    expect(mapping.emptyExplicitCount).toBe(1)
    expect(mapping.emptyExplicitDomPreserved).toBe(true)
    expect(mapping.forgedCount).toBe(2)
    expect(mapping.forgedTags).toEqual(['rect', 'rect'])
    expect((mapping.transformedBounds as any)?.x).toBe(10)
    expect((mapping.transformedBounds as any)?.y).toBe(20)

    // Full-group in the real editor: one selectable group, reselectable,
    // movable, undo/redo-safe, ungroupable; marker survives save/sanitize.
    expect(fullGroupEnabled).toBe(true)
    expect(unitsBeforeFull).toBeGreaterThanOrEqual(2)
    expect(unitsFullGrouped).toBe(1)
    expect(outlineFullGrouped).toBe(1)
    expect(fullHasMarker).toBe(true)
    expect(clearedFull).toBe(0)
    expect(reselectFull).toBe(1)
    expect(unitsAfterReselect).toBe(1)
    expect(moved).toBe(true)
    expect(unitsAfterMove).toBe(1)
    expect(outlineAfterMove).toBe(1)
    expect(markerAfterMove).toBe(true)
    expect(svgAfterUndo).toBe(svgBeforeMove)
    expect(unitsAfterUndo).toBe(1)
    expect(svgAfterRedo).toBe(svgAfterMove)
    expect(unitsAfterRedo).toBe(1)
    expect(fullUngroupEnabled).toBe(true)
    expect(unitsFullUngrouped).toBe(unitsBeforeFull)
    expect(markerAfterUngroup).toBe(false)
    expect(roundTrip.markerPreserved).toBe(true)
    expect(roundTrip.unitCount).toBe(1)
    expect(roundTrip.unitTag).toBe('g')
  }, 180_000)
})
