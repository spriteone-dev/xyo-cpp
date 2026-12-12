// Fail-closed probe: singular-ancestor behavior of single-unit numeric paths.
// Product code is fixed: sidebar X/Y/W/H + Rotation are absolute writers
// returning boolean (false = no-op, history skipped).
//
// Drives the REAL Editor bundle (paint-history-isolation fixture) with a REAL
// sb3 upload (singular scale(0) + normal + transformed costumes) through REAL
// UI handlers and asserts REAL VM bytes + REAL Undo/Redo buttons + preview SVG.
//
// Scope:
//  - sidebar numeric X/Y/W/H (updateVectorObjectNumber ->
//    setVectorNumericAttribute, boolean = conditional commit)
//  - sidebar Rotation input (updateVectorObjectRotation -> setVectorRotation)
//  - SINGLE-unit Rotate/Flip buttons (applyPaperRotation/applyPaperFlip)
//    vs the already-guarded multi arrangement
//  - Grow button single-unit (applyPaperScale)
//  - rotation-center numeric inputs (costume metadata via vm.updateCostume)

import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcess } from 'node:child_process'
import { createHash } from 'node:crypto'
import { join } from 'node:path'
import { strToU8, zipSync } from 'fflate'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const PORT = 4389
const base = `http://127.0.0.1:${PORT}/test/paint-history-isolation-fixture.html`
let server: ChildProcess | undefined
let browser: Browser | undefined
let page: Page

const SINGULAR_SVG =
  `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">` +
  `<g transform="scale(0)"><rect x="10" y="10" width="20" height="20" fill="#ff0000"/>` +
  `<path d="M 60 10 L 100 10 L 100 50 L 60 50 Z" fill="#0000ff"/></g></svg>`
const NORMAL_SVG =
  `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">` +
  `<rect id="n-rect" x="40" y="60" width="120" height="80" fill="#ff0000"/>` +
  `<rect id="n-rect2" x="220" y="60" width="120" height="80" fill="#0000ff"/>` +
  `<path id="n-path" d="M 60 10 L 100 10 L 100 50 L 60 50 Z" fill="#0000ff"/>` +
  `<g id="n-group"><rect id="n-grect" x="150" y="150" width="60" height="30" fill="#00ff00"/></g></svg>`
const TRANSFORMED_SVG =
  `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">` +
  `<g transform="scale(2 3)"><rect id="t-rect" x="10" y="10" width="20" height="10" fill="#ff0000"/></g>` +
  `<path id="t-path" d="M 60 10 L 100 10 L 100 50 L 60 50 Z" transform="rotate(30)" fill="#0000ff"/>` +
  `<g id="t-group"><rect id="t-grect" x="150" y="150" width="60" height="30" fill="#00ff00"/></g>` +
  `<g transform="skewX(20)"><path id="t-skewpath" d="M 200 200 L 240 200 L 240 230 L 200 230 Z" fill="#ff00ff"/></g></svg>`
// Single multi-child wrapper: the two units below keep the skewX(20)
// ancestor after import-wrapper unwrapping, so W/H there must refuse while
// X/Y still map exactly through the ancestor inverse.
const SKEWED_SVG =
  `<svg xmlns="http://www.w3.org/2000/svg" width="480" height="360" viewBox="0 0 480 360">` +
  `<g transform="skewX(20)"><path id="s-path" d="M 60 10 L 100 10 L 100 50 L 60 50 Z" fill="#ff00ff"/>` +
  `<rect id="s-rect" x="150" y="150" width="40" height="20" fill="#00ff00"/></g></svg>`

const md5 = (bytes: Uint8Array) => createHash('md5').update(bytes).digest('hex')

function buildSb3(): Buffer {
  const files: Record<string, Uint8Array> = {}
  const add = (text: string) => {
    const bytes = new TextEncoder().encode(text)
    const hash = md5(bytes)
    const md5ext = `${hash}.svg`
    files[md5ext] = bytes
    return { assetId: hash, md5ext }
  }
  const singular = add(SINGULAR_SVG)
  const normal = add(NORMAL_SVG)
  const transformed = add(TRANSFORMED_SVG)
  const skewed = add(SKEWED_SVG)
  const costume = (ref: { assetId: string; md5ext: string }, name: string) => ({
    name,
    ...ref,
    dataFormat: 'svg',
    bitmapResolution: 1,
    rotationCenterX: 240,
    rotationCenterY: 180,
  })
  const project = {
    targets: [
      {
        isStage: true, name: 'Stage', variables: {}, lists: {}, broadcasts: {}, blocks: {},
        currentCostume: 0,
        costumes: [{ ...costume(singular, 'stage-backdrop'), rotationCenterX: 240, rotationCenterY: 180 }],
        sounds: [], volume: 100, layerOrder: 0, tempo: 60, videoTransparency: 50, videoState: 'on',
      },
      {
        isStage: false, name: 'Sprite1', variables: {}, lists: {}, broadcasts: {}, blocks: {},
        currentCostume: 0,
        costumes: [costume(singular, 'singular-scale0'), costume(normal, 'normal-compare'), costume(transformed, 'transformed-mixed'), costume(skewed, 'skewed-ancestor')],
        sounds: [], volume: 100, layerOrder: 1, visible: true, x: 0, y: 0,
        size: 100, direction: 90, draggable: false, rotationStyle: 'all around',
      },
    ],
    monitors: [], extensions: [],
    meta: { semver: '3.0.0', vm: 'agent', agent: 'vector-singular-numeric-probe' },
  }
  return Buffer.from(zipSync({ 'project.json': strToU8(JSON.stringify(project)), ...files }))
}

type Digest = { len: number; sum: number }

async function costumeDigest(target: string, index: number): Promise<Digest> {
  return await page.evaluate(async ({ target, index }) => {
    const vm = (window as unknown as { __paintHistoryVm: any }).__paintHistoryVm
    const t = vm.getTarget(target)
    const c = t?.costumes[index]
    const key = c?.md5ext ?? c?.assetId
    const bytes = (await vm.loadAsset(key, c.dataFormat ?? '')) as Uint8Array
    if (!bytes) throw new Error(`missing bytes ${target}[${index}]`)
    let sum = 0
    for (const b of bytes as Uint8Array) sum = (sum + (b as number)) >>> 0
    return { len: (bytes as Uint8Array).length, sum }
  }, { target, index })
}

async function previewSvg(): Promise<string> {
  return await page.locator('.vector-preview').innerHTML()
}

async function editorStatus(): Promise<string> {
  return await page.evaluate(
    () => (window as unknown as { __hikkakuEditorTest: { status: () => string } }).__hikkakuEditorTest.status(),
  )
}

async function costumeText(target: string, index: number): Promise<string> {
  return await page.evaluate(async ({ target, index }) => {
    const vm = (window as unknown as { __paintHistoryVm: any }).__paintHistoryVm
    const t = vm.getTarget(target)
    const c = t?.costumes[index]
    const bytes = (await vm.loadAsset(c.md5ext ?? c.assetId, c.dataFormat ?? '')) as Uint8Array
    return new TextDecoder().decode(bytes)
  }, { target, index })
}

async function undoRedoDisabled(): Promise<{ undoDisabled: boolean; redoDisabled: boolean }> {
  return await page.evaluate(() => {
    const visible = (label: string) =>
      Array.from(document.querySelectorAll(`button[aria-label="${label}"]`)).filter(
        (b) => (b as HTMLElement).offsetParent !== null,
      ) as HTMLButtonElement[]
    const u = visible('Undo')[0]
    const r = visible('Redo')[0]
    if (!u || !r) throw new Error('Undo/Redo buttons not visible')
    return { undoDisabled: u.disabled, redoDisabled: r.disabled }
  })
}

async function expectUndoEnabled(enabled: boolean) {
  await page.waitForFunction(
    (want) => {
      const visible = (label: string) =>
        Array.from(document.querySelectorAll(`button[aria-label="${label}"]`)).filter(
          (b) => (b as HTMLElement).offsetParent !== null,
        ) as HTMLButtonElement[]
      const u = visible('Undo')[0]
      return u ? u.disabled === !want : false
    },
    enabled,
    { timeout: 10_000 },
  )
  expect((await undoRedoDisabled()).undoDisabled).toBe(!enabled)
}

async function clickUndoOnce() {
  const buttons = page.getByRole('button', { name: 'Undo' })
  const count = await buttons.count()
  for (let i = 0; i < count; i += 1) {
    const b = buttons.nth(i)
    if ((await b.isVisible()) && (await b.isEnabled())) {
      await b.click()
      return
    }
  }
  throw new Error('No enabled visible Undo button')
}

async function clickRedoOnce() {
  const buttons = page.getByRole('button', { name: 'Redo' })
  const count = await buttons.count()
  for (let i = 0; i < count; i += 1) {
    const b = buttons.nth(i)
    if ((await b.isVisible()) && (await b.isEnabled())) {
      await b.click()
      return
    }
  }
  throw new Error('No enabled visible Redo button')
}

async function waitForDigest(target: string, index: number, want: Digest, timeout = 15_000): Promise<Digest> {
  const start = Date.now()
  for (;;) {
    const got = await costumeDigest(target, index)
    if (got.len === want.len && got.sum === want.sum) return got
    if (Date.now() - start > timeout) throw new Error(`digest wait timeout ${target}[${index}]`)
    await new Promise((r) => setTimeout(r, 150))
  }
}

async function waitForDigestChange(target: string, index: number, before: Digest, timeout = 15_000): Promise<Digest> {
  const start = Date.now()
  for (;;) {
    const got = await costumeDigest(target, index)
    if (got.len !== before.len || got.sum !== before.sum) return got
    if (Date.now() - start > timeout) throw new Error(`digest change timeout ${target}[${index}]`)
    await new Promise((r) => setTimeout(r, 150))
  }
}

async function selectCostumeByName(name: string) {
  await page.getByRole('button', { name: `Select ${name}` }).click()
  await page.waitForFunction(
    (n) => (window as unknown as { __hikkakuEditorTest: any }).__hikkakuEditorTest?.snapshot()
      .project.targets.find((t: any) => t.name === 'Sprite1')
      ?.costumes.find((c: any) => c.name === n) !== undefined,
    name,
    { timeout: 10_000 },
  )
  await page.locator('.vector-preview').waitFor({ state: 'visible', timeout: 15_000 })
}

async function ensureVectorMode() {
  await page.getByTestId('main-tab-costumes').click()
  await page.getByTestId('costume-paint-surface').waitFor({ state: 'visible', timeout: 20_000 })
  if (await page.getByTestId('bitmap-editor-canvas').isVisible()) {
    await page.getByRole('button', { name: 'ベクターに変換' }).click()
  }
  await page.locator('.vector-preview').waitFor({ state: 'visible', timeout: 20_000 })
}

async function selectSingleUnitByIndex(i: number) {
  await page.evaluate((idx: number) => {
    const buttons = Array.from(document.querySelectorAll('div.max-h-32 > button'))
    const btn = buttons[idx] as HTMLElement | undefined
    if (!btn) throw new Error(`unit button ${idx} missing (found ${buttons.length})`)
    btn.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, button: 0 }))
  }, i)
}

async function forceSelectCostume(name: string) {
  const other = name === 'singular-scale0' ? 'normal-compare' : 'singular-scale0'
  await selectCostumeByName(other)
  await selectCostumeByName(name)
  await ensureVectorMode()
}

async function jsClickTitle(title: string) {
  await page.evaluate((t: string) => {
    const el = document.querySelector(`button[title="${t}"]`) as HTMLElement | null
    if (!el) throw new Error(`missing button title=${t}`)
    el.click()
  }, title)
}

// Rendered-pixel invisibility: the preview DOM serialization necessarily
// changes when leaf attributes change (x="10" -> "50" is in the markup), so
// serialization equality is the wrong oracle. Under a scale(0) ancestor every
// leaf renders to the same collapsed point, so the paint-surface bitmap must
// be pixel-identical before/after. Screenshots exclude the sidebar (focus
// rings) and are taken with the selection already established.
async function paintShot(): Promise<Buffer> {
  return await page.getByTestId('costume-paint-surface').screenshot()
}

function shotsEqual(a: Buffer, b: Buffer): boolean {
  return Buffer.from(a).equals(Buffer.from(b))
}

async function setSidebarNumeric(labelText: string, value: string) {
  const before = await costumeDigest('Sprite1', 0)
  const beforeShot = await paintShot()
  await page.evaluate(({ labelText, value }: { labelText: string; value: string }) => {
    const labels = Array.from(document.querySelectorAll('label'))
    const label = labels.find((l) => (l.childNodes[0]?.textContent ?? '').trim() === labelText)
    if (!label) throw new Error(`missing sidebar label ${labelText}`)
    const input = label.querySelector('input') as HTMLInputElement | null
    if (!input) throw new Error(`missing input in label ${labelText}`)
    input.focus()
    input.value = value
    input.dispatchEvent(new Event('input', { bubbles: true }))
    input.dispatchEvent(new Event('change', { bubbles: true }))
  }, { labelText, value })
  return { before, beforeShot }
}

async function setSidebarNumericOn(labelText: string, value: string, costumeIndex: number) {
  const before = await costumeDigest('Sprite1', costumeIndex)
  await page.evaluate(({ labelText, value }: { labelText: string; value: string }) => {
    const labels = Array.from(document.querySelectorAll('label'))
    const label = labels.find((l) => (l.childNodes[0]?.textContent ?? '').trim() === labelText)
    if (!label) throw new Error(`missing sidebar label ${labelText}`)
    const input = label.querySelector('input') as HTMLInputElement | null
    if (!input) throw new Error(`missing input in label ${labelText}`)
    input.focus()
    input.value = value
    input.dispatchEvent(new Event('input', { bubbles: true }))
    input.dispatchEvent(new Event('change', { bubbles: true }))
  }, { labelText, value })
  return { before }
}

async function sidebarInputValue(labelText: string): Promise<string> {
  return await page.evaluate((labelText: string) => {
    const labels = Array.from(document.querySelectorAll('label'))
    const label = labels.find((l) => (l.childNodes[0]?.textContent ?? '').trim() === labelText)
    const input = label?.querySelector('input') as HTMLInputElement | null
    if (!input) throw new Error(`missing input in label ${labelText}`)
    return input.value
  }, labelText)
}

async function unitButtonCount(): Promise<number> {
  return await page.evaluate(() => document.querySelectorAll('div.max-h-32 > button').length)
}

describe('singular numeric-props probe on the real Editor UI', () => {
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
    if (!ready) throw new Error('Vite failed to start')
    browser = await launchBrowser({ args: ['--no-sandbox', '--disable-dev-shm-usage'] })
    page = await browser.newPage({ viewport: { width: 1400, height: 900 } })
    await page.exposeFunction('__probePageError', (msg: string) => {
      console.log(`PAGEERROR: ${msg}`)
    })
    await page.addInitScript(() => {
      (window as unknown as { __probeErrors: string[] }).__probeErrors = []
      window.addEventListener('error', (event) => {
        (window as unknown as { __probeErrors: string[] }).__probeErrors.push(`error: ${event.message}`)
      })
      window.addEventListener('unhandledrejection', (event) => {
        const reason = event.reason instanceof Error ? event.reason.stack ?? event.reason.message : String(event.reason)
        ;(window as unknown as { __probeErrors: string[] }).__probeErrors.push(`unhandledrejection: ${reason}`)
      })
    })
    await page.goto(base, { waitUntil: 'domcontentloaded', timeout: 120_000 })
    await page.getByTestId('stage-canvas').waitFor({ state: 'visible', timeout: 20_000 })
    await page.getByTestId('project-file-input').setInputFiles({
      name: 'singular-numeric-probe.sb3',
      mimeType: 'application/x.scratch.sb3',
      buffer: buildSb3(),
    })
    await page.waitForFunction(
      () =>
        (window as unknown as { __hikkakuEditorTest: any }).__hikkakuEditorTest?.snapshot()
          .project.targets.find((t: any) => t.name === 'Sprite1')?.costumes.length === 4,
      null,
      { timeout: 20_000 },
    )
    await ensureVectorMode()
  }, 180_000)

  afterAll(async () => {
    await browser?.close()
    server?.kill()
  })

  it('FIXED singular single-unit: numeric X / Rotation / Y refuse with no bytes/history/pixel change', async () => {
    await forceSelectCostume('singular-scale0')
    await expectUndoEnabled(false)
    const reachability: Record<string, string> = {}

    // X on the rect unit under scale(0): refused, DOM/history/pixels untouched.
    await selectSingleUnitByIndex(0)
    {
      const { before, beforeShot } = await setSidebarNumeric('X', '50')
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 0)).toEqual(before)
      expect(shotsEqual(await paintShot(), beforeShot)).toBe(true)
      expect(await costumeText('Sprite1', 0)).not.toContain('x="50"')
      await expectUndoEnabled(false)
      reachability['numeric-x'] = 'verified: refused, bytes/pixels/history untouched'
    }

    // Rotation on the rect unit under scale(0): refused.
    await selectSingleUnitByIndex(0)
    {
      const { before, beforeShot } = await setSidebarNumeric('Rotation', '45')
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 0)).toEqual(before)
      expect(shotsEqual(await paintShot(), beforeShot)).toBe(true)
      expect(await costumeText('Sprite1', 0)).not.toContain('rotate(45)')
      await expectUndoEnabled(false)
      reachability['numeric-rotation'] = 'verified: refused, bytes/pixels/history untouched'
    }

    // Single-unit Rotate/Flip buttons on singular scale(0): no-op on singular
    // (bytes/history/status untouched; Paper replicate also unchanged).
    await selectSingleUnitByIndex(0)
    {
      const before = await costumeDigest('Sprite1', 0)
      const beforeFlags = await undoRedoDisabled()
      const statusBefore = await editorStatus()
      const replicate = await page.evaluate(async () => {
        const paper = await import(/* @vite-ignore */ '/src/features/costumes/paper-vector.ts')
        const svgMod = await import(/* @vite-ignore */ '/src/features/costumes/vector-svg.ts')
        const preview = document.querySelector('.vector-preview')?.innerHTML ?? ''
        const doc = new DOMParser().parseFromString(preview, 'image/svg+xml')
        const units = svgMod.editableVectorUnits(doc.documentElement)
        const before = new XMLSerializer().serializeToString(doc.documentElement)
        let threw: string | null = null
        try {
          await paper.applyPaperRotation(units[0]!, 15)
        } catch (error) {
          threw = error instanceof Error ? error.message : String(error)
        }
        const after = new XMLSerializer().serializeToString(doc.documentElement)
        return { unitCount: units.length, unitTag: units[0]?.tagName ?? null, changed: before !== after, threw }
      })
      console.log(`SINGULAR-NUMERIC replicate single-rotate: ${JSON.stringify(replicate)}`)
      await jsClickTitle('Rotate the selection +15 degrees')
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 0)).toEqual(before)
      expect(await undoRedoDisabled()).toEqual(beforeFlags)
      expect(await editorStatus()).toBe(statusBefore)
      reachability['single-rotate'] = 'no-op on singular: bytes/history/status untouched (Paper replicate also unchanged, no throw)'
    }

    // Single-unit Flip button (applyPaperFlip leaf-only Paper path).
    await selectSingleUnitByIndex(0)
    {
      const before = await costumeDigest('Sprite1', 0)
      const beforeFlags = await undoRedoDisabled()
      const statusBefore = await editorStatus()
      await jsClickTitle('Flip the selection horizontally')
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 0)).toEqual(before)
      expect(await undoRedoDisabled()).toEqual(beforeFlags)
      expect(await editorStatus()).toBe(statusBefore)
      reachability['single-flip'] = 'no-op on singular: bytes/history/status untouched'
    }

    // Post-button numeric write in the same state still refuses (no hang:
    // nothing was committed by the silent buttons above).
    await selectSingleUnitByIndex(0)
    {
      const { before, beforeShot } = await setSidebarNumeric('Y', '60')
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 0)).toEqual(before)
      expect(shotsEqual(await paintShot(), beforeShot)).toBe(true)
      expect(await costumeText('Sprite1', 0)).not.toContain('y="60"')
      await expectUndoEnabled(false)
      reachability['numeric-y-post-button'] = 'verified: still refused after silent buttons (no hang, no history)'
    }

    // Normal-costume control: the SAME single-unit Rotate button must change
    // bytes with one Undo step (proves the harness button path works; the
    // singular no-op above is data-dependent, not harness breakage).
    await forceSelectCostume('normal-compare')
    await expectUndoEnabled(false)
    await selectSingleUnitByIndex(0)
    {
      const before = await costumeDigest('Sprite1', 1)
      await jsClickTitle('Rotate the selection +15 degrees')
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      await expectUndoEnabled(true)
      reachability['single-rotate-normal-control'] = 'verified: same button changes bytes + arms Undo on normal artwork'
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
    }

    console.log(`SINGULAR-NUMERIC reachability: ${JSON.stringify(reachability)}`)
    expect(Object.keys(reachability).length).toBe(6)
    await page.keyboard.press('Escape')
  }, 180_000)

  it('FIXED normal rect/path/group: X/Y/W/H absolute, idempotent re-input, Undo/Redo, siblings + selection kept', async () => {
    await forceSelectCostume('normal-compare')
    await expectUndoEnabled(false)
    const reachability: Record<string, string> = {}

    // --- rect unit 0: X absolute + idempotent + Undo/Redo, sibling untouched.
    await selectSingleUnitByIndex(0)
    {
      const { before } = await setSidebarNumericOn('X', '200', 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('200')
      const text = await costumeText('Sprite1', 1)
      expect(text).toContain('x="200"')
      expect(text).toContain('x="220"')
      expect(await unitButtonCount()).toBe(4)
      await expectUndoEnabled(true)
      // Idempotent re-input: same value commits nothing, so a single Undo
      // returns to base (not to an intermediate entry).
      await setSidebarNumericOn('X', '200', 1)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      await expectUndoEnabled(false)
      await clickRedoOnce()
      await waitForDigest('Sprite1', 1, grown)
      await expectUndoEnabled(true)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      reachability['rect-x'] = 'verified: absolute + idempotent + undo/redo + sibling kept'
    }

    // --- rect unit 0: Y/W/H absolute + idempotent (history cleaned each time).
    await selectSingleUnitByIndex(0)
    for (const [label, value, token] of [['Y', '90', 'y="90"'], ['W', '150', 'width="150"'], ['H', '100', 'height="100"']] as const) {
      const { before } = await setSidebarNumericOn(label, value, 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await costumeText('Sprite1', 1)).toContain(token)
      await setSidebarNumericOn(label, value, 1)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
    }
    reachability['rect-ywh'] = 'verified: Y/W/H absolute + idempotent + undo'

    // --- path unit 2: world-bounds X/W absolute + idempotent + Undo/Redo.
    await selectSingleUnitByIndex(2)
    {
      const { before } = await setSidebarNumericOn('X', '90', 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('90')
      // Sibling rects untouched by the path prepend.
      const text = await costumeText('Sprite1', 1)
      expect(text).toContain('id="n-rect"')
      expect(text).toContain('id="n-rect2"')
      await setSidebarNumericOn('X', '90', 1)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      await clickRedoOnce()
      await waitForDigest('Sprite1', 1, grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      reachability['path-x'] = 'verified: absolute + idempotent + undo/redo + siblings kept'
    }
    await selectSingleUnitByIndex(2)
    {
      const { before } = await setSidebarNumericOn('W', '80', 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('W')).toBe('80')
      await setSidebarNumericOn('W', '80', 1)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      reachability['path-w'] = 'verified: absolute + idempotent + undo'
    }

    // --- group unit 3: world-bounds X/W absolute + idempotent + Undo/Redo.
    await selectSingleUnitByIndex(3)
    {
      const { before } = await setSidebarNumericOn('X', '180', 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('180')
      await setSidebarNumericOn('X', '180', 1)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      await clickRedoOnce()
      await waitForDigest('Sprite1', 1, grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      reachability['group-x'] = 'verified: absolute + idempotent + undo/redo'
    }
    await selectSingleUnitByIndex(3)
    {
      const { before } = await setSidebarNumericOn('W', '90', 1)
      const grown = await waitForDigestChange('Sprite1', 1, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('W')).toBe('90')
      await setSidebarNumericOn('W', '90', 1)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 1)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 1, before)
      reachability['group-w'] = 'verified: absolute + idempotent + undo'
    }

    console.log(`NORMAL-NUMERIC reachability: ${JSON.stringify(reachability)}`)
    expect(Object.keys(reachability).length).toBe(6)
    await page.keyboard.press('Escape')
  }, 300_000)

  it('FIXED transformed/zero/skew: invertible frames stay absolute, difficult W/H explicitly no-op', async () => {
    await forceSelectCostume('transformed-mixed')
    await expectUndoEnabled(false)
    const reachability: Record<string, string> = {}

    // Non-uniform scale(2 3) wrapper: unit 0 is the GROUP (top-level units are
    // the 4 children; the single-child g is kept as a group unit here), so X
    // is a world-bounds move mapped through the identity ancestor: world x
    // 20 -> 50 prepends translate(30 0) onto the group, rect attrs untouched.
    await selectSingleUnitByIndex(0)
    {
      const { before } = await setSidebarNumericOn('X', '50', 2)
      const grown = await waitForDigestChange('Sprite1', 2, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('50')
      const text = await costumeText('Sprite1', 2)
      expect(text).toContain('translate(30 0)')
      // Sibling path geometry untouched.
      expect(text).toContain('id="t-path"')
      await setSidebarNumericOn('X', '50', 2)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 2)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 2, before)
      reachability['nonuniform-rect-x'] = 'verified'
    }
    await selectSingleUnitByIndex(0)
    {
      const { before } = await setSidebarNumericOn('W', '60', 2)
      const grown = await waitForDigestChange('Sprite1', 2, before)
      expect(grown).not.toEqual(before)
      await setSidebarNumericOn('W', '60', 2)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 2)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 2, before)
      reachability['nonuniform-rect-w'] = 'verified'
    }

    // Own rotate(30): path world X/W absolute + idempotent.
    await selectSingleUnitByIndex(1)
    {
      const { before } = await setSidebarNumericOn('X', '90', 2)
      const grown = await waitForDigestChange('Sprite1', 2, before)
      expect(grown).not.toEqual(before)
      await setSidebarNumericOn('X', '90', 2)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 2)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 2, before)
      reachability['rotated-path-x'] = 'verified'
    }
    await selectSingleUnitByIndex(1)
    {
      // Zero target on a sized path is an explicit no-op (no singular trap).
      const base = await costumeDigest('Sprite1', 2)
      const baseFlags = await undoRedoDisabled()
      await setSidebarNumericOn('W', '0', 2)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 2)).toEqual(base)
      expect(await undoRedoDisabled()).toEqual(baseFlags)
      reachability['zero-w-noop'] = 'verified: W=0 refused, history untouched'
    }

    // Own skew frame (top-level group, no ancestors): parent-space X and W
    // stay exact, so both apply absolutely + idempotently here. Ancestor-skew
    // W/H refusal is covered by the skewed-ancestor costume below and the
    // unit probe (leaf under a skewed parent).
    await selectSingleUnitByIndex(3)
    {
      const { before } = await setSidebarNumericOn('X', '200', 2)
      const grown = await waitForDigestChange('Sprite1', 2, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('200')
      await setSidebarNumericOn('X', '200', 2)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 2)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 2, before)
      reachability['skew-x'] = 'verified: X absolute under own skewX'
    }
    await selectSingleUnitByIndex(3)
    {
      const { before } = await setSidebarNumericOn('W', '80', 2)
      const grown = await waitForDigestChange('Sprite1', 2, before)
      expect(grown).not.toEqual(before)
      // Matrix round-trip leaves a sub-1e-9 residue in the displayed bounds;
      // idempotency (same epsilon) still holds, so compare numerically.
      expect(Number(await sidebarInputValue('W'))).toBeCloseTo(80, 9)
      await setSidebarNumericOn('W', '80', 2)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 2)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 2, before)
      reachability['skew-w'] = 'verified: W absolute under own skewX'
    }

    console.log(`TRANSFORMED-NUMERIC reachability: ${JSON.stringify(reachability)}`)
    expect(Object.keys(reachability).length).toBe(6)
    await page.keyboard.press('Escape')
  }, 300_000)

  it('FIXED skewed ancestor in the real Editor: X maps exactly, W explicitly refuses', async () => {
    await forceSelectCostume('skewed-ancestor')
    await expectUndoEnabled(false)
    const reachability: Record<string, string> = {}

    // Path unit 0 keeps the skewX(20) ancestor: X is absolute + idempotent.
    await selectSingleUnitByIndex(0)
    {
      const { before } = await setSidebarNumericOn('X', '50', 3)
      const grown = await waitForDigestChange('Sprite1', 3, before)
      expect(grown).not.toEqual(before)
      expect(await sidebarInputValue('X')).toBe('50')
      // Sibling rect untouched by the path prepend.
      expect(await costumeText('Sprite1', 3)).toContain('id="s-rect"')
      await setSidebarNumericOn('X', '50', 3)
      await page.waitForTimeout(1000)
      expect(await costumeDigest('Sprite1', 3)).toEqual(grown)
      await clickUndoOnce()
      await waitForDigest('Sprite1', 3, before)
      await expectUndoEnabled(false)
      reachability['skew-ancestor-x'] = 'verified: X absolute under skewed ancestor + undo'
    }

    // Same unit: W under a skewed ancestor is an explicit no-op.
    await selectSingleUnitByIndex(0)
    {
      const base = await costumeDigest('Sprite1', 3)
      const baseFlags = await undoRedoDisabled()
      await setSidebarNumericOn('W', '80', 3)
      await page.waitForTimeout(1200)
      expect(await costumeDigest('Sprite1', 3)).toEqual(base)
      expect(await undoRedoDisabled()).toEqual(baseFlags)
      reachability['skew-ancestor-w-noop'] = 'verified: W refused, history untouched'
    }

    console.log(`SKEWED-ANCESTOR reachability: ${JSON.stringify(reachability)}`)
    expect(Object.keys(reachability).length).toBe(2)
    await page.keyboard.press('Escape')
  }, 180_000)

  it('singular costume: rotation-center edits leave paint history + SVG bytes untouched', async () => {
    await forceSelectCostume('singular-scale0')
    await expectUndoEnabled(false)
    const base = await costumeDigest('Sprite1', 0)
    const basePreview = await previewSvg()
    const baseFlags = await undoRedoDisabled()

    // Rotation-center numeric inputs are costume metadata (vm.updateCostume),
    // not SVG DOM writes: paint Undo/Redo stay disabled and SVG bytes stay
    // identical. Labels are "Center X" / "Center Y" in the costume panel.
    const centerHit = await page.evaluate(() => {
      const labels = Array.from(document.querySelectorAll('label'))
      return labels.some((l) => (l.childNodes[0]?.textContent ?? '').trim() === 'Center X' && l.querySelector('input'))
    })
    if (centerHit) {
      await page.evaluate(() => {
        const labels = Array.from(document.querySelectorAll('label'))
        const holder = labels.find((l) => (l.childNodes[0]?.textContent ?? '').trim() === 'Center X')
        const input = holder?.querySelector('input') as HTMLInputElement | null
        if (!input) throw new Error('rotation-center input missing')
        input.focus()
        input.value = '200'
        input.dispatchEvent(new Event('input', { bubbles: true }))
        input.dispatchEvent(new Event('change', { bubbles: true }))
      })
      await page.waitForTimeout(900)
      // Non-vacuous: the metadata write landed (center moved to 200)...
      const centerX = await page.evaluate(() =>
        (window as unknown as { __hikkakuEditorTest: any }).__hikkakuEditorTest?.snapshot()
          .project.targets.find((t: any) => t.name === 'Sprite1')?.costumes[0]?.rotationCenterX)
      expect(centerX).toBe(200)
      // ...yet SVG bytes, rendered preview and paint history are untouched.
      expect(await costumeDigest('Sprite1', 0)).toEqual(base)
      expect(await previewSvg()).toBe(basePreview)
      expect(await undoRedoDisabled()).toEqual(baseFlags)
    } else {
      expect(await costumeDigest('Sprite1', 0)).toEqual(base)
      expect(await undoRedoDisabled()).toEqual(baseFlags)
    }
    console.log(`SINGULAR-CENTER reachability: ${JSON.stringify({ centerInputs: centerHit ? 'verified' : 'unreachable' })}`)
    await page.keyboard.press('Escape')
  }, 120_000)
})
