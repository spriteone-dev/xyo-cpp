import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process'
import { existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs'
import { createServer } from 'node:net'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { inflateSync } from 'node:zlib'
import { createDefaultProject } from '@hikkaku/vm'
import { strToU8, zipSync } from 'fflate'
import { type Browser, type BrowserContext, type Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = import.meta.dir.replace(/\/test$/, '')
const appSource = readEditorSources(join(root, 'src'))
const distRoot = join(root, 'dist')
// Stage canvas control is transferred to OffscreenCanvas for the worker renderer,
// so any direct stage.getContext() readback throws InvalidStateError by design.
// Keep every stage pixel assertion on the compositor path (element screenshot via
// CDP Page.captureScreenshot) and never touch the stage canvas context.
// Artifacts stay in an independent OS temp dir and are never written into the repo.
const artifactRoot = mkdtempSync(join(tmpdir(), 'xyo-editor-conformance-'))
// Never hardcode the preview port: 4173 is frequently occupied by a stale
// `vite preview` from another run. Binding to it with --strictPort would make
// our spawn fail while waitForServer still sees the foreign server and tests
// its stale dist. Instead the OS assigns a free loopback port per run and every
// navigation uses the matching baseUrl.
let previewPort = 0
let baseUrl = ''

function readEditorSources(directory: string): string {
  return readdirSync(directory, { withFileTypes: true })
    .map((entry) => {
      const path = join(directory, entry.name)
      if (entry.isDirectory()) return readEditorSources(path)
      return /\.(svelte|ts)$/.test(entry.name) ? readFileSync(path, 'utf8') : ''
    })
    .join('\n')
}

let server: ChildProcessWithoutNullStreams | undefined
let browser: Browser | undefined
let context: BrowserContext | undefined
let page: Page | undefined
const consoleErrors: string[] = []
// Diagnostics for the preview child we actually spawned. waitForServer must
// inspect these so an early bind failure can never silently fall through to a
// foreign server (e.g. a stale preview still listening on 4173).
let serverOutput = ''
let serverExit: { code: number | null; signal: NodeJS.Signals | null } | null = null
let serverSpawnError: Error | null = null

const requiredSourceSignals = [
  ['project title input', 'aria-label="Project title"'],
  ['open project control', 'aria-label="Open project"'],
  ['project file input', 'data-testid="project-file-input"'],
  ['export project control', 'aria-label="Export project"'],
  ['green flag control', 'aria-label="Green flag"'],
  ['stop-all control', 'aria-label="Stop all"'],
  ['code tab', 'data-testid={`main-tab-${tab.id}`}'],
  ['costumes tab', "'costumes'"],
  ['sounds tab', "'sounds'"],
  ['Blockly host', 'data-testid="blockly-host"'],
  ['stage canvas', 'data-testid="stage-canvas"'],
  ['sprite add control', 'aria-label="Choose sprite"'],
  ['sprite import control', 'data-testid="sprite-file-input"'],
  ['sprite backpack control', 'aria-label="Backpack target"'],
  ['costume add control', 'aria-label="Add costume"'],
  ['sound add control', 'aria-label="Add sound"'],
  ['library dialog', 'role="dialog"'],
  ['monitor slider labels', 'aria-label="Monitor slider min"'],
  ['sound waveform control', 'aria-label="Sound waveform selection"'],
]

const visualSourceSignals = [
  ['stage aspect ratio', 'aspect-[4/3]'],
  ['mobile grid fallback', 'grid-cols-1'],
  ['desktop work surface grid', 'lg:grid-cols'],
  ['Blockly hidden instead of unmounted', "visible ? '' : 'hidden'"],
  ['paint color input', 'aria-label="Paint color"'],
  ['vector object resize label', 'Resize selected vector object ${handle.id}'],
  ['sound selection handles', 'aria-label="Move selection start"'],
  ['costume checkerboard painted as CSS', 'conic-gradient(#e8eef7'],
]

describe('editor browser conformance', () => {
  beforeAll(async () => {
    mkdirSync(artifactRoot, { recursive: true })
    // Ask the OS for a free loopback port instead of assuming 4173 is ours.
    previewPort = await getFreePort()
    baseUrl = `http://127.0.0.1:${previewPort}`
    serverOutput = ''
    serverExit = null
    serverSpawnError = null
    server = spawn(
      process.execPath,
      ['x', 'vite', 'preview', '--host', '127.0.0.1', '--port', String(previewPort), '--strictPort'],
      {
        cwd: root,
        env: { ...process.env, NO_COLOR: '1' },
      },
    )
    server.on('error', (error) => {
      serverSpawnError = error
    })
    server.on('exit', (code, signal) => {
      serverExit = { code, signal }
    })
    server.stdout?.on('data', (chunk) => {
      serverOutput += chunk.toString()
    })
    server.stderr?.on('data', (chunk) => {
      serverOutput += chunk.toString()
    })
    await waitForServer(server, baseUrl)

    browser = await launchBrowser({ args: ['--no-sandbox', '--disable-dev-shm-usage'] })
    context = await browser.newContext({
      acceptDownloads: true,
      viewport: { width: 1280, height: 800 },
      deviceScaleFactor: 1,
    })
    page = await context.newPage()
    page.on('console', (message) => {
      if (message.type() === 'error') consoleErrors.push(message.text())
    })
    page.on('pageerror', (error) => consoleErrors.push(error.message))
    await page.goto(baseUrl, { waitUntil: 'networkidle' })
    await page.getByTestId('stage-canvas').waitFor({ state: 'visible' })
  })

  afterAll(async () => {
    await context?.close()
    await browser?.close()
    server?.kill()
  })

  it('opens runtime settings and toggles turbo and theme', async () => {
    const currentPage = requirePage()
    const settings = currentPage.getByRole('button', { name: '設定', exact: true })
    await settings.click()
    const dialog = currentPage.getByRole('dialog', { name: '設定' })
    expect(await dialog.isVisible()).toBe(true)
    expect(await dialog.evaluate((element) => element.matches(':modal'))).toBe(true)
    expect(
      await dialog
        .getByRole('navigation', { name: '設定セクション' })
        .getByText('ランタイム')
        .isVisible(),
    ).toBe(true)
    const toggle = dialog.getByRole('switch', { name: 'ターボモード' })
    const before = await toggle.getAttribute('aria-checked')
    await toggle.click()
    await currentPage.waitForFunction(
      (previous) =>
        document
          .querySelector('[role="switch"][aria-label="ターボモード"]')
          ?.getAttribute('aria-checked') !== previous,
      before,
    )
    await toggle.click()
    await currentPage.waitForFunction(
      (previous) =>
        document
          .querySelector('[role="switch"][aria-label="ターボモード"]')
          ?.getAttribute('aria-checked') === previous,
      before,
    )
    await currentPage.keyboard.press('Escape')
    await dialog.waitFor({ state: 'detached' })
    expect(await settings.evaluate((element) => document.activeElement === element)).toBe(true)
    await settings.click()
    await currentPage.mouse.click(5, 5)
    await dialog.waitFor({ state: 'detached' })
    await currentPage.getByRole('button', { name: 'ダークモードに切り替え' }).click()
    expect(await currentPage.locator('html').getAttribute('data-theme')).toBe('dark')
    await settings.click()
    expect(await dialog.evaluate((element) => getComputedStyle(element).backgroundColor)).toBe(
      'rgb(30, 41, 59)',
    )
    await dialog.getByRole('button', { name: '設定を閉じる' }).click()
    await currentPage.getByRole('button', { name: 'ライトモードに切り替え' }).click()
  })

  it('keeps Blockly input values readable in dark mode', async () => {
    const currentPage = requirePage()
    const colors = await currentPage.evaluate(() => {
      const root = document.documentElement
      const previousTheme = root.dataset.theme
      root.dataset.theme = 'dark'
      const value = document.querySelector('.blocklyInputField > .blocklyText')
      const label = document.querySelector('.blocklyLabelField > .blocklyText')
      const dropdown = document.querySelector('.blocklyDropdownField > .blocklyText')
      const result = [value, label, dropdown].map(
        (element) => element && getComputedStyle(element).fill,
      )
      if (previousTheme === undefined) delete root.dataset.theme
      else root.dataset.theme = previousTheme
      return result
    })
    expect(colors).toEqual(['rgb(87, 94, 117)', 'rgb(248, 250, 252)', 'rgb(248, 250, 252)'])
  })

  it('keeps required workflow regions wired in source and production assets', () => {
    for (const [label, signal] of requiredSourceSignals) {
      expect(appSource, `Missing editor region/control: ${label}`).toContain(signal)
    }

    expect(existsSync(distRoot), 'Run the editor build before conformance checks').toBe(true)
    const html = readFileSync(join(distRoot, 'index.html'), 'utf8')
    expect(html).toContain('<div id="app">')
    expect(html).toContain('type="module"')
    expect(html).toContain('stylesheet')

    const assetNames = readdirSync(join(distRoot, 'assets'))
    const jsAssets = assetNames.filter((asset) => asset.endsWith('.js'))
    const cssAssets = assetNames.filter((asset) => asset.endsWith('.css'))
    expect(jsAssets.length, 'Expected JavaScript chunks in dist/assets').toBeGreaterThan(0)
    expect(cssAssets.length, 'Expected CSS chunks in dist/assets').toBeGreaterThan(0)
    for (const asset of [...jsAssets, ...cssAssets]) {
      expect(
        statSync(join(distRoot, 'assets', asset)).size,
        `Expected non-empty built asset ${asset}`,
      ).toBeGreaterThan(0)
    }
  })

  it('keeps visual layout invariants and captures reviewed viewport screenshots', async () => {
    const currentPage = requirePage()
    const visualReport: Record<string, unknown> = { generated: '2026-05-15', viewports: {} }
    for (const [label, signal] of visualSourceSignals) {
      expect(appSource, `Missing visual/layout invariant: ${label}`).toContain(signal)
    }
    expect(appSource, 'Sprite pane list must hide runtime clone targets').toContain(
      '!target.isStage && !target.isClone',
    )

    for (const viewport of [
      { name: 'mobile', width: 360, height: 740 },
      { name: 'tablet', width: 768, height: 1024 },
      { name: 'desktop', width: 1280, height: 800 },
      { name: 'wide', width: 1440, height: 900 },
    ]) {
      await currentPage.setViewportSize({ width: viewport.width, height: viewport.height })
      await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
      const toggle = currentPage.getByRole('button', { name: 'ステージ', exact: true })
      if (viewport.width < 1024) {
        expect(await currentPage.getByTestId('stage-pane').isVisible()).toBe(false)
        await toggle.click()
      } else {
        expect(await toggle.isVisible()).toBe(false)
      }
      await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })
      const screenshotPath = join(artifactRoot, `${viewport.name}.png`)
      await currentPage.screenshot({ path: screenshotPath, fullPage: true })
      const metrics = await stageCanvasMetrics(currentPage)
      ;(visualReport.viewports as Record<string, unknown>)[viewport.name] = {
        screenshotBytes: statSync(screenshotPath).size,
        stageClientWidth: metrics.clientWidth,
        stageClientHeight: metrics.clientHeight,
        backingWidth: metrics.backingWidth,
        backingHeight: metrics.backingHeight,
        nonWhitePixels: metrics.nonWhitePixels,
      }
      expect(metrics.backingWidth, `${viewport.name} backing width`).toBe(480)
      expect(metrics.backingHeight, `${viewport.name} backing height`).toBe(360)
      expect(
        Math.abs(metrics.aspect - 4 / 3),
        `${viewport.name} visible stage aspect`,
      ).toBeLessThan(0.03)
      expect(
        metrics.nonWhitePixels,
        `${viewport.name} stage pixel matrix should not be blank`,
      ).toBeGreaterThan(25)
      const { overflowCount, offenders, fixtureDetected } = await currentPage.evaluate(() => {
        // Text-based overflow detection: measure the rendered text itself (per-line
        // Range rects) against the control's own box instead of relying on
        // scrollWidth/scrollHeight, which also grow when an intentionally
        // out-of-bounds decoration (e.g. the target card's absolute delete icon
        // at -right-3 -top-3) sticks out while the label text itself fits.
        function controlHasTextOverflow(element: HTMLElement): boolean {
          const style = getComputedStyle(element)
          const rect = element.getBoundingClientRect()
          if (
            style.visibility === 'hidden' ||
            style.display === 'none' ||
            rect.width === 0 ||
            rect.height === 0
          )
            return false
          if (element.classList.contains('truncate')) return false
          // Inputs have no child decorations, so their scroll box still reflects
          // the edited text itself. Keep the original intent for them.
          if (element instanceof HTMLInputElement || element instanceof HTMLTextAreaElement) {
            return (
              element.scrollWidth > element.clientWidth + 2 ||
              element.scrollHeight > element.clientHeight + 2
            )
          }
          const elementRect = element.getBoundingClientRect()
          const walker = document.createTreeWalker(element, NodeFilter.SHOW_TEXT, {
            acceptNode(node) {
              const value = node.nodeValue ?? ''
              if (value.trim().length === 0) return NodeFilter.FILTER_REJECT
              const parent = (node as Text).parentElement
              if (!parent) return NodeFilter.FILTER_REJECT
              const parentStyle = getComputedStyle(parent)
              if (parentStyle.display === 'none' || parentStyle.visibility === 'hidden') {
                return NodeFilter.FILTER_REJECT
              }
              // Intentional ellipsis clipping (Tailwind `truncate` or raw
              // text-overflow:ellipsis) is not a mobile overflow failure.
              const truncator = parent.closest('.truncate')
              if (truncator && element.contains(truncator)) return NodeFilter.FILTER_REJECT
              let cursor: HTMLElement | null = parent
              while (cursor && cursor !== element.parentElement) {
                const cursorStyle = getComputedStyle(cursor)
                const clipsHorizontally =
                  cursorStyle.overflowX === 'hidden' || cursorStyle.overflowX === 'clip'
                const clipsBoth =
                  cursorStyle.overflow === 'hidden' || cursorStyle.overflow === 'clip'
                if (
                  (clipsHorizontally || clipsBoth) &&
                  cursorStyle.textOverflow === 'ellipsis' &&
                  cursorStyle.whiteSpace === 'nowrap'
                ) {
                  return NodeFilter.FILTER_REJECT
                }
                if (cursor === element) break
                cursor = cursor.parentElement
              }
              return NodeFilter.FILTER_ACCEPT
            },
          })
          const range = document.createRange()
          let textNode: Text | null
          // biome-ignore lint/suspicious/noAssignInExpressions: TreeWalker iteration
          while ((textNode = walker.nextNode() as Text | null)) {
            range.selectNodeContents(textNode)
            const lineRects = range.getClientRects()
            for (const lineRect of lineRects) {
              if (lineRect.width === 0 && lineRect.height === 0) continue
              // Each Range rect is one actually rendered line; compare it with
              // the control box (2px tolerance keeps the previous strictness).
              if (
                lineRect.right > elementRect.right + 2 ||
                lineRect.left < elementRect.left - 2 ||
                lineRect.bottom > elementRect.bottom + 2 ||
                lineRect.top < elementRect.top - 2
              ) {
                return true
              }
            }
          }
          return false
        }
        const elements = [
          ...document.querySelectorAll('button, input, [role="tab"], [role="button"]'),
        ] as HTMLElement[]
        const offenders = elements
          .filter((element) => controlHasTextOverflow(element))
          .map((element) => ({
            tag: element.tagName.toLowerCase(),
            role: element.getAttribute('role'),
            label:
              element.getAttribute('aria-label') ??
              element.getAttribute('data-testid') ??
              (element.textContent ?? '').trim().slice(0, 40),
          }))
        // Synthetic fixture: long untruncated text in a narrow control must be
        // flagged by the same detector, proving the check is not relaxed.
        const probe = document.createElement('button')
        probe.textContent = `溢れ検出用フィクスチャ${'あいうえお'.repeat(20)}ABCDEFGHIJKLMNOPQRSTUVWXYZ`.repeat(2)
        probe.style.cssText =
          'position:fixed;left:8px;top:8px;width:48px;max-width:48px;height:24px;' +
          'white-space:nowrap;overflow:hidden;padding:0;border:0;'
        document.body.appendChild(probe)
        const fixtureDetected = controlHasTextOverflow(probe)
        probe.remove()
        return { overflowCount: offenders.length, offenders, fixtureDetected }
      })
      expect(
        fixtureDetected,
        'overflow detector must flag the synthetic long-text fixture',
      ).toBe(true)
      expect(
        overflowCount,
        `${viewport.name} viewport has overflowing control text: ${JSON.stringify(offenders)}`,
      ).toBe(0)
    }
    writeFileSync(
      join(artifactRoot, 'approved-visual-diff-report.json'),
      `${JSON.stringify(visualReport, null, 2)}\n`,
    )
  }, 30000)

  it('renders a nonblank stage and keeps Blockly mounted across tab switches', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    expect(await nonWhiteStagePixelCount(currentPage)).toBeGreaterThan(25)
    expect(
      await currentPage.getByTestId('blockly-host').locator('.blocklySvg').count(),
    ).toBeGreaterThan(0)

    await currentPage.getByTestId('main-tab-costumes').click()
    expect(await selectedTab(currentPage)).toBe('costumes')
    expect(
      await currentPage.getByTestId('blockly-host').locator('.blocklySvg').count(),
    ).toBeGreaterThan(0)

    await currentPage.getByTestId('main-tab-sounds').click()
    expect(await selectedTab(currentPage)).toBe('sounds')
    expect(
      await currentPage.getByTestId('blockly-host').locator('.blocklySvg').count(),
    ).toBeGreaterThan(0)

    await currentPage.getByTestId('main-tab-code').click()
    expect(await selectedTab(currentPage)).toBe('code')
    expect(
      await currentPage.getByTestId('blockly-host').locator('.blocklySvg').count(),
    ).toBeGreaterThan(0)
  })

  it('keeps the costume checkerboard while dragging artwork', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })
    await currentPage.getByTestId('main-tab-costumes').click()

    const surface = currentPage.getByTestId('costume-paint-surface')
    await surface.waitFor({ state: 'visible' })
    const checkerboard = () =>
      surface.evaluate((element) => getComputedStyle(element).backgroundImage)
    expect(await checkerboard()).toContain('conic-gradient')
    // The checkerboard must not live on a canvas: painting it there let the runtime
    // clear it mid-drag, which dropped the background until the pointer was released.
    expect(await surface.evaluate((element) => element.querySelectorAll('canvas').length)).toBe(1)

    const object = currentPage.locator('[data-vector-object]:not([data-vector-path-point])').first()
    const box = await object.boundingBox()
    if (!box) throw new Error('Missing vector object bounds')
    await currentPage.mouse.move(box.x + box.width / 2, box.y + box.height / 2)
    await currentPage.mouse.down()
    try {
      await currentPage.mouse.move(box.x + box.width / 2 + 36, box.y + box.height / 2 + 24, {
        steps: 6,
      })
      expect(await checkerboard()).toContain('conic-gradient')
    } finally {
      await currentPage.mouse.up()
    }
  })

  it('does not rasterize vector previews into the bitmap editing canvas', async () => {
    const currentPage = requirePage()
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.evaluate(() => {
      const original = CanvasRenderingContext2D.prototype.drawImage
      ;(window as any).__bitmapPreviewDraws = 0
      CanvasRenderingContext2D.prototype.drawImage = function (
        ...args: Parameters<typeof original>
      ) {
        if (this.canvas.dataset.testid === 'bitmap-editor-canvas')
          (window as any).__bitmapPreviewDraws++
        return original.apply(this, args)
      } as typeof original
    })
    await currentPage.getByTestId('main-tab-costumes').click()
    await currentPage
      .locator('[data-vector-object]:not([data-vector-path-point])')
      .first()
      .waitFor({ state: 'visible' })
    expect(await currentPage.evaluate(() => (window as any).__bitmapPreviewDraws)).toBe(0)
  })

  it('keeps a vector brush stroke active while dragging with touch', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('main-tab-costumes').click()
    const surface = currentPage.getByTestId('costume-paint-surface')
    await surface.getByTestId('bitmap-editor-canvas').waitFor({ state: 'attached' })
    await currentPage.getByRole('button', { name: 'Brush', exact: true }).click()
    expect(await surface.evaluate((element) => getComputedStyle(element).touchAction)).toBe('none')
    const box = await surface.boundingBox()
    if (!box) throw new Error('Missing costume paint surface')
    const session = await currentPage.context().newCDPSession(currentPage)
    await session.send('Emulation.setTouchEmulationEnabled', { enabled: true, maxTouchPoints: 1 })
    try {
      const x = box.x + box.width / 2
      const y = box.y + box.height / 2
      await session.send('Input.dispatchTouchEvent', {
        type: 'touchStart',
        touchPoints: [{ x, y }],
      })
      await session.send('Input.dispatchTouchEvent', {
        type: 'touchMove',
        touchPoints: [{ x: x + 35, y: y + 25 }],
      })
      const preview = surface.getByTestId('vector-brush-preview')
      const path = preview.locator('path')
      await path.waitFor({ state: 'attached', timeout: 10_000 })
      const firstD = await path.getAttribute('d')
      expect((firstD ?? '').trim().length).toBeGreaterThan(0)
      expect((firstD ?? '').trim().endsWith('Z')).toBe(true)
      // Closed-fill preview parity: solid fill, never a centerline stroke.
      expect(await path.getAttribute('stroke')).toBe('none')
      expect(((await path.getAttribute('fill')) ?? '').trim().length).toBeGreaterThan(0)
      expect(firstD).toContain('L')
      expect(firstD).toContain('A')
      await session.send('Input.dispatchTouchEvent', {
        type: 'touchMove',
        touchPoints: [{ x: x + 70, y: y + 50 }],
      })
      await currentPage.waitForFunction(
        (previous) => {
          const d =
            document
              .querySelector('[data-testid="vector-brush-preview"] path')
              ?.getAttribute('d') ?? ''
          return d.trim().length > 0 && d.trim().endsWith('Z') && d !== previous
        },
        firstD,
        { timeout: 10_000 },
      )
      const secondD = await path.getAttribute('d')
      expect((secondD ?? '').trim().length).toBeGreaterThan(0)
      expect((secondD ?? '').trim().endsWith('Z')).toBe(true)
      expect(secondD).not.toBe(firstD)
      expect(secondD).toContain('L')
      expect(secondD).toContain('A')
      await session.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] })
    } finally {
      try {
        await session.send('Emulation.setTouchEmulationEnabled', { enabled: false })
      } finally {
        await session.detach()
      }
    }
  }, 30000)

  it('fullscreen stage control expands the stage pane instead of the code workspace', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByTestId('stage-pane').getByRole('button', { name: 'Fullscreen' }).click()

    const layout = await currentPage.evaluate(() => {
      const editor = document.querySelector<HTMLElement>('[data-testid="editor-workspace"]')
      const stage = document.querySelector<HTMLElement>('[data-testid="stage-pane"]')
      return {
        editorDisplay: editor ? getComputedStyle(editor).display : '',
        editorPosition: editor ? getComputedStyle(editor).position : '',
        stagePosition: stage ? getComputedStyle(stage).position : '',
        stageRect: stage?.getBoundingClientRect().toJSON(),
        visibleBlocklyToolboxCount: [
          ...document.querySelectorAll<HTMLElement>('.blocklyToolbox, .blocklyToolboxDiv'),
        ].filter((element) => {
          const rect = element.getBoundingClientRect()
          const style = getComputedStyle(element)
          return (
            style.display !== 'none' &&
            style.visibility !== 'hidden' &&
            rect.width > 0 &&
            rect.height > 0
          )
        }).length,
      }
    })

    expect(layout.editorDisplay).toBe('none')
    expect(layout.editorPosition).not.toBe('fixed')
    expect(layout.stagePosition).toBe('fixed')
    expect(layout.stageRect).toMatchObject({ x: 0, y: 0, width: 1280, height: 800 })
    expect(layout.visibleBlocklyToolboxCount).toBe(0)
  })

  it('centers toolbox category labels under their icons', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.locator('.blocklyToolboxCategoryLabel').first().waitFor({ state: 'visible' })

    const offsets = await currentPage.locator('.blocklyToolboxCategoryContainer').evaluateAll((categories) =>
      categories.map((category) => {
        const label = category.querySelector('.blocklyToolboxCategoryLabel')!.getBoundingClientRect()
        const row = category.getBoundingClientRect()
        return Math.abs(label.left + label.width / 2 - (row.left + row.width / 2))
      }),
    )
    expect(offsets.length).toBeGreaterThan(0)
    for (const offset of offsets) expect(offset).toBeLessThan(1)
  })

  it('keeps the flyout scrollbar at the palette edge after resizing the code area', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.locator('.blocklyFlyoutScrollbar').first().waitFor({ state: 'attached' })

    const expectScrollbarAtPaletteEdge = async () => {
      await currentPage.waitForFunction(() => {
        const flyout = document.querySelector<SVGSVGElement>('.blocklyToolboxFlyout')
        if (!flyout) return false
        const paletteRect = flyout.getBoundingClientRect()
        return [...document.querySelectorAll<SVGElement>('.blocklyFlyoutScrollbar')].some((scrollbar) => {
          const scrollbarRect = scrollbar.getBoundingClientRect()
          return scrollbarRect.height > 0 && Math.abs(paletteRect.right - scrollbarRect.right - 3) < 2
        })
      })
    }

    await expectScrollbarAtPaletteEdge()
    await currentPage.setViewportSize({ width: 800, height: 948 })
    await currentPage.locator('.blocklyToolboxCategory', { hasText: '動き' }).first().click()
    await expectScrollbarAtPaletteEdge()
    for (const width of ['', '70%', '90%', '100%']) {
      await currentPage.getByTestId('blockly-host').evaluate((host, value) => {
        const flyout = host.querySelector<SVGSVGElement>('.blocklyToolboxFlyout')!
        const scrollbar = [...host.querySelectorAll<SVGElement>('.blocklyFlyoutScrollbar')]
          .find((element) => element.getBoundingClientRect().height > 0 && element.getBoundingClientRect().left > flyout.getBoundingClientRect().left)!
        scrollbar.style.transform = 'translate(10000px, 0px)'
        if (value) host.style.width = value
      }, width)
      await expectScrollbarAtPaletteEdge()
    }
  })

  it('refreshes the variables flyout after creating a variable', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.locator('.blocklyToolboxCategory', { hasText: '変数' }).click()
    expect(await currentPage.locator('.blocklyFlyout .blocklyDraggable').count()).toBe(0)

    await currentPage.getByText('Make a Variable', { exact: true }).click()
    await currentPage.getByTestId('data-dialog-name').fill('score')
    await currentPage.getByRole('button', { name: 'OK' }).click()
    await currentPage.waitForFunction(() => {
      const texts = [...document.querySelectorAll('.blocklyFlyout .blocklyText')].map(
        (node) => node.textContent,
      )
      return texts.includes('score')
    })

    const next = await snapshot(currentPage)
    const stage = next.project.targets.find((target) => target.isStage)
    expect(Object.values(stage?.variables ?? {}).some((variable) => variable[0] === 'score')).toBe(
      true,
    )
    expect(
      await currentPage.locator('.blocklyFlyout .blocklyDraggable').count(),
    ).toBeGreaterThanOrEqual(5)

    await currentPage.getByText('Make a List', { exact: true }).click()
    await currentPage.getByTestId('data-dialog-name').fill('items')
    await currentPage.getByLabel('このスプライトのみ').check()
    await currentPage.getByRole('button', { name: 'OK' }).click()
    await currentPage.waitForFunction(() => {
      const texts = [...document.querySelectorAll('.blocklyFlyout .blocklyText')].map(
        (node) => node.textContent,
      )
      return texts.includes('items')
    })

    const withList = await snapshot(currentPage)
    const sprite = withList.project.targets.find((target) => !target.isStage)
    expect(Object.values(sprite?.lists ?? {}).some((list) => list[0] === 'items')).toBe(true)
    const dataBlockFills = await currentPage.evaluate(() => {
      return [
        ...document.querySelectorAll<SVGPathElement>(
          '.blocklyFlyout .blocklyDraggable .blocklyPath',
        ),
      ]
        .map((path) => path.getAttribute('fill')?.toLowerCase())
        .filter(Boolean)
    })
    expect(dataBlockFills).toContain('#ff8c1a')
    expect(dataBlockFills).toContain('#ff661a')
  }, 30000)

  it('refreshes sound block menus after adding sounds', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByTestId('main-tab-sounds').click()
    await currentPage.getByLabel('Add sound').click()
    await currentPage.getByRole('menuitem', { name: 'Blank sound' }).click()
    await waitForSnapshot(currentPage, (state) =>
      selectedTarget(state).sounds.some((sound) => sound.name === 'sound1'),
    )

    await currentPage.getByTestId('main-tab-code').click()
    await currentPage.locator('.blocklyToolboxCategory', { hasText: '音' }).click()
    await currentPage.waitForFunction(() => {
      const texts = [...document.querySelectorAll('.blocklyFlyout .blocklyText')].map((node) =>
        node.textContent?.trim(),
      )
      return texts.includes('sound1')
    })

    const soundBlockLabels = await currentPage.evaluate(() => {
      return [...document.querySelectorAll('.blocklyFlyout .blocklyText')]
        .map((node) => node.textContent?.trim())
        .filter(Boolean)
    })
    expect(soundBlockLabels).toContain('sound1')
    expect(soundBlockLabels).not.toContain('pop')
  })

  it('keeps renderer resize and pixel matrix stable across viewport and stage size changes', async () => {
    const currentPage = requirePage()
    for (const viewport of [
      { width: 828, height: 1044 },
      { width: 390, height: 844 },
      { width: 1280, height: 800 },
      { width: 1600, height: 900 },
    ]) {
      await currentPage.setViewportSize(viewport)
      await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
      const toggle = currentPage.getByRole('button', { name: 'ステージ', exact: true })
      if (viewport.width < 1024) {
        expect(await currentPage.getByTestId('stage-pane').isVisible()).toBe(false)
        const extension = currentPage.getByTestId('open-extension-library')
        await extension.click({ trial: true, timeout: 3000 })
        const button = (await toggle.boundingBox())!
        expect(button.x).toBeGreaterThan(viewport.width / 2)
        expect(button.x + button.width).toBeCloseTo(viewport.width)
        const bounds = (await extension.boundingBox())!
        expect(bounds.y + bounds.height).toBeLessThanOrEqual(button.y)
        await toggle.click()
      } else {
        expect(await toggle.isVisible()).toBe(false)
      }
      await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })
      await expectStageMatrix(currentPage)
      // Current stage size control is the resizable stage pane handle
      // (keyboard: ArrowLeft widens, ArrowRight narrows), not Small/Large buttons.
      // The handle is display:none in the single-column mobile layout, so it is
      // exercised only where the layout offers it; the matrix itself is asserted
      // on every viewport.
      const stageResizer = currentPage.getByRole('button', { name: 'Resize stage pane' })
      if (await stageResizer.isVisible()) {
        await stageResizer.focus()
        const paneWidth = (): Promise<number> =>
          currentPage
            .getByTestId('stage-pane')
            .evaluate((element) => element.getBoundingClientRect().width)
        const paneWidthBefore = await paneWidth()
        await stageResizer.press('ArrowLeft')
        await currentPage.waitForFunction(
          (before) =>
            document
              .querySelector('[data-testid="stage-pane"]')
              ?.getBoundingClientRect().width !== before,
          paneWidthBefore,
        )
        await expectStageMatrix(currentPage)
        await stageResizer.press('ArrowRight')
        await currentPage.waitForFunction(
          (before) =>
            document
              .querySelector('[data-testid="stage-pane"]')
              ?.getBoundingClientRect().width === before,
          paneWidthBefore,
        )
      }
      await expectStageMatrix(currentPage)
      if (viewport.width < 1024) {
        await currentPage.getByLabel('Sprite x', { exact: true }).waitFor()
        await toggle.click()
        expect(await currentPage.getByTestId('editor-workspace').isVisible()).toBe(true)
        await currentPage.getByTestId('stage-pane').waitFor({ state: 'hidden' })
      }
    }
  }, 30000)

  it('drags sprites on the stage and updates VM coordinates', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    const canvas = currentPage.getByTestId('stage-canvas')
    await canvas.waitFor({ state: 'visible' })

    const box = await canvas.boundingBox()
    if (!box) throw new Error('Missing stage canvas bounds')
    const before = selectedTarget(await snapshot(currentPage))
    await currentPage.mouse.move(box.x + box.width / 2, box.y + box.height / 2)
    await currentPage.mouse.down()
    await currentPage.mouse.move(box.x + box.width / 2 + 96, box.y + box.height / 2 + 48, {
      steps: 8,
    })
    await currentPage.mouse.up()

    await waitForSnapshot(currentPage, (state) => {
      const sprite = selectedTarget(state)
      return (
        Math.abs((sprite.x ?? 0) - (before.x ?? 0)) > 10 ||
        Math.abs((sprite.y ?? 0) - (before.y ?? 0)) > 10
      )
    })
    const after = selectedTarget(await snapshot(currentPage))
    expect(after.x ?? 0).toBeGreaterThan(before.x ?? 0)
    expect(after.y ?? 0).toBeLessThan(before.y ?? 0)
  })

  it('drives sprite, costume, and sound workflows and verifies VM state', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const initial = await snapshot(currentPage)
    expect(spriteNames(initial)).toEqual(['Sprite1'])

    await currentPage.getByLabel('Choose sprite').click()
    await currentPage.getByTestId('library-item-Abby').click()
    let next = await snapshot(currentPage)
    expect(spriteNames(next)).toContain('Abby')
    expect(spriteNames(next)).toHaveLength(2)

    currentPage.once('dialog', (dialog) => dialog.accept('BrowserSprite'))
    await currentPage.getByLabel('Rename target').click()
    next = await snapshot(currentPage)
    expect(spriteNames(next)).toContain('BrowserSprite')

    await currentPage.getByLabel('Duplicate target').click()
    next = await snapshot(currentPage)
    expect(spriteNames(next).some((name) => name.startsWith('BrowserSprite copy'))).toBe(true)

    const beforeDeleteCount = spriteNames(next).length
    await currentPage.getByLabel('Delete target').click()
    next = await snapshot(currentPage)
    expect(spriteNames(next).length).toBe(beforeDeleteCount - 1)

    await currentPage.getByLabel('Restore deleted sprite').click()
    next = await snapshot(currentPage)
    expect(spriteNames(next).length).toBe(beforeDeleteCount)

    await currentPage.getByTestId('main-tab-costumes').click()
    const selectedBeforeCostume = selectedTarget(next)
    const costumeCount = selectedBeforeCostume.costumes.length
    await currentPage.getByLabel('Add costume').click()
    next = await snapshot(currentPage)
    expect(selectedTarget(next).costumes.length).toBe(costumeCount + 1)

    await currentPage.getByTestId('asset-tab-sounds').click()
    const soundCount = selectedTarget(next).sounds.length
    await currentPage.getByLabel('Add sound').click()
    next = await snapshot(currentPage)
    expect(selectedTarget(next).sounds.length).toBe(soundCount + 1)
    expect(consoleErrors).toEqual([])
  }, 30000)

  it('imports, rejects, repeats, and exports project files in the browser', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const fixture = createDefaultProject()
    fixture.targets[1]!.name = 'ImportedSprite'
    const fixturePath = join(artifactRoot, 'import-project.json')
    writeFileSync(fixturePath, JSON.stringify(fixture), 'utf8')

    await currentPage.getByTestId('project-file-input').setInputFiles(fixturePath)
    await waitForSnapshot(currentPage, (state) => spriteNames(state).includes('ImportedSprite'))
    expect(spriteNames(await snapshot(currentPage))).toEqual(['ImportedSprite'])

    currentPage.once('dialog', (dialog) => dialog.accept('MutatedAfterImport'))
    await currentPage.getByLabel('Rename target').click()
    await waitForSnapshot(currentPage, (state) => spriteNames(state).includes('MutatedAfterImport'))

    await currentPage.getByTestId('project-file-input').setInputFiles(fixturePath)
    await waitForSnapshot(
      currentPage,
      (state) =>
        spriteNames(state).includes('ImportedSprite') &&
        !spriteNames(state).includes('MutatedAfterImport'),
    )

    const bumpedFixture = createDefaultProject()
    bumpedFixture.targets[1]!.name = 'BumpProtectedSprite'
    bumpedFixture.targets[1]!.blocks = {
      flag: { opcode: 'event_whenflagclicked', next: 'move', topLevel: true, x: -400, y: -320 },
      move: { opcode: 'motion_movesteps', parent: 'flag', inputs: { STEPS: [1, [4, '5']] } },
    }
    const bumpedFixturePath = join(artifactRoot, 'bump-protected-project.json')
    writeFileSync(bumpedFixturePath, JSON.stringify(bumpedFixture), 'utf8')
    await currentPage.getByTestId('project-file-input').setInputFiles(bumpedFixturePath)
    await waitForSnapshot(currentPage, (state) =>
      spriteNames(state).includes('BumpProtectedSprite'),
    )
    await currentPage.waitForTimeout(500)
    expect(await editorStatus(currentPage)).toBe('Project loaded')
    expect(selectedTarget(await snapshot(currentPage)).blocks.flag?.x).toBe(-400)

    const beforeBadImport = spriteNames(await snapshot(currentPage))
    const invalidPath = join(artifactRoot, 'invalid-project.json')
    writeFileSync(invalidPath, '{broken json', 'utf8')
    await currentPage.getByTestId('project-file-input').setInputFiles(invalidPath)
    await waitForStatus(currentPage, (value) => value.length > 0 && value !== 'Project loaded')
    expect(spriteNames(await snapshot(currentPage))).toEqual(beforeBadImport)

    const downloadPromise = currentPage.waitForEvent('download')
    await currentPage.getByLabel('Export project').click()
    const download = await downloadPromise
    expect(download.suggestedFilename().endsWith('.json')).toBe(true)
  }, 30000)

  it('imports and exports SB3 and Sprite3 archives in the browser', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    project.targets[1]!.name = 'ArchiveProjectSprite'
    project.targets[1]!.blocks = {
      flag: { opcode: 'event_whenflagclicked', next: 'move', topLevel: true, x: 32, y: 32 },
      move: {
        opcode: 'motion_movesteps',
        parent: 'flag',
        next: null,
        inputs: { STEPS: [1, [4, '10']] },
      },
    }
    const sb3Path = join(artifactRoot, 'archive-project.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).blocks.flag?.opcode === 'event_whenflagclicked',
    )

    const sb3DownloadPromise = currentPage.waitForEvent('download')
    await currentPage.getByRole('button', { name: 'SB3' }).click()
    expect((await sb3DownloadPromise).suggestedFilename().endsWith('.sb3')).toBe(true)

    const sprite = structuredClone(project.targets[1]!)
    sprite.name = 'ImportedSprite3'
    const sprite3Path = join(artifactRoot, 'archive-sprite.sprite3')
    writeFileSync(sprite3Path, zipSync({ 'sprite.json': strToU8(JSON.stringify(sprite)) }))

    await currentPage.getByTestId('sprite-file-input').setInputFiles(sprite3Path)
    await waitForSnapshot(currentPage, (state) => spriteNames(state).includes('ImportedSprite3'))
    expect(spriteNames(await snapshot(currentPage))).toContain('ImportedSprite3')

    await currentPage.getByTestId('target-card-ImportedSprite3').click()
    const sprite3DownloadPromise = currentPage.waitForEvent('download')
    await currentPage.getByLabel('Export target').click()
    expect((await sprite3DownloadPromise).suggestedFilename().endsWith('.sprite3')).toBe(true)
  }, 30000)

  it('keeps Scratch-style pen transparency visible in scanline SB3 projects', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 900, height: 650 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByRole('button', { name: 'ステージ', exact: true }).click()
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage
      .getByTestId('project-file-input')
      .setInputFiles(join(root, '../../..', 'ルービックキューブ.sb3'))
    await waitForSnapshot(currentPage, (state) => spriteNames(state).includes('renderer'))
    await currentPage.getByLabel('Green flag').click()
    await currentPage.waitForTimeout(1200)

    const metrics = await rubikTransparencyMetrics(currentPage)
    expect(metrics.nonWhitePixels).toBeGreaterThan(12000)
    expect(metrics.greenPixels).toBeGreaterThan(5000)
    expect(metrics.variedGreenRatio).toBeGreaterThan(0.9)
    expect(metrics.greenAverageDeviation).toBeGreaterThan(90)
  }, 30000)

  it('preserves the first sprite workspace when loading an SB3 with the default sprite id', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    project.targets[1]!.blocks = {
      flag: { opcode: 'event_whenflagclicked', next: 'move', topLevel: true, x: 32, y: 32 },
      move: {
        opcode: 'motion_movesteps',
        parent: 'flag',
        next: null,
        inputs: { STEPS: [1, [4, '10']] },
      },
    }
    const sb3Path = join(artifactRoot, 'default-id-blocks.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).blocks.flag?.opcode === 'event_whenflagclicked',
    )
    expect(selectedTarget(await snapshot(currentPage)).blocks.move?.opcode).toBe('motion_movesteps')
  }, 30000)

  it('keeps loaded procedure arguments and shadow value blocks through workspace sync', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.variables.total = ['total', 0]
    sprite.blocks = {
      flag: { opcode: 'event_whenflagclicked', next: 'callAdd', topLevel: true, x: 32, y: 32 },
      callAdd: {
        opcode: 'procedures_call',
        parent: 'flag',
        mutation: {
          proccode: 'add %n',
          argumentids: '["arg1"]',
          argumentnames: '["amount"]',
          argumentdefaults: '["1"]',
        },
        inputs: { arg1: [1, [4, '5']] },
      },
      definition: {
        opcode: 'procedures_definition',
        next: 'changeTotal',
        topLevel: true,
        x: 32,
        y: 160,
        inputs: { custom_block: [1, 'prototype'] },
      },
      prototype: {
        opcode: 'procedures_prototype',
        parent: 'definition',
        shadow: true,
        mutation: {
          proccode: 'add %n',
          argumentids: '["arg1"]',
          argumentnames: '["amount"]',
          argumentdefaults: '["1"]',
          warp: 'false',
        },
      },
      changeTotal: {
        opcode: 'data_changevariableby',
        parent: 'definition',
        fields: { VARIABLE: ['total', 'total'] },
        inputs: { VALUE: [2, 'amountReporter'] },
      },
      amountReporter: {
        opcode: 'argument_reporter_string_number',
        parent: 'changeTotal',
        fields: { VALUE: ['amount'] },
      },
    }
    const sb3Path = join(artifactRoot, 'procedure-argument-roundtrip.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).blocks.callAdd?.opcode === 'procedures_call',
    )
    await currentPage.waitForFunction(() =>
      Boolean(window.__hikkakuEditorTest?.workspaceBlocks().prototype),
    )
    const callText = await currentPage
      .locator('.blocklyWorkspace .blocklyDraggable[data-id="callAdd"] .blocklyText')
      .allTextContents()
    expect(callText.join(' ')).toContain('add')
    expect(callText.join(' ')).not.toContain('%n')
    const synced = await currentPage.evaluate(() => window.__hikkakuEditorTest!.syncWorkspace())
    const blocks = selectedTarget(synced).blocks
    expect(blocks.callAdd?.mutation?.proccode).toBe('add %n')
    expect(blocks.callAdd?.inputs?.arg1).toEqual([1, [4, '5']])
    expect(blocks.prototype?.shadow).toBe(true)
    expect(blocks.prototype?.mutation?.argumentnames).toBe('["amount"]')
    expect(blocks.amountReporter?.fields?.VALUE).toEqual(['amount'])
  }, 30000)

  it('does not render procedure prototype argument shadows as loose workspace blocks', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.blocks = {
      definition: {
        opcode: 'procedures_definition',
        topLevel: true,
        x: 32,
        y: 160,
        inputs: { custom_block: [1, 'prototype'] },
      },
      prototype: {
        opcode: 'procedures_prototype',
        parent: 'definition',
        shadow: true,
        mutation: {
          proccode: 'draw skyscraper %n %n %n',
          argumentids: '["input0","input1","input2"]',
          argumentnames: '["windows?","distance?","style?"]',
          argumentdefaults: '[1,1,1]',
          warp: 'true',
        },
      },
      prototypeArg0: {
        opcode: 'argument_reporter_string_number',
        parent: 'prototype',
        fields: { VALUE: ['windows?', null] },
        shadow: true,
        topLevel: false,
      },
      prototypeArg1: {
        opcode: 'argument_reporter_string_number',
        parent: 'prototype',
        fields: { VALUE: ['distance?', null] },
        shadow: true,
        topLevel: false,
      },
      prototypeArg2: {
        opcode: 'argument_reporter_string_number',
        parent: 'prototype',
        fields: { VALUE: ['style?', null] },
        shadow: true,
        topLevel: false,
      },
    }
    const sb3Path = join(artifactRoot, 'procedure-prototype-argument-shadows.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await currentPage.waitForFunction(() =>
      Boolean(window.__hikkakuEditorTest?.workspaceBlocks().prototype),
    )
    const loosePrototypeArgs = await currentPage
      .locator('.blocklyWorkspace .blocklyDraggable[data-id^="prototypeArg"]')
      .count()
    expect(loosePrototypeArgs).toBe(0)
    const synced = await currentPage.evaluate(() => window.__hikkakuEditorTest!.syncWorkspace())
    const blocks = selectedTarget(synced).blocks
    expect(blocks.prototypeArg0?.parent).toBe('prototype')
    expect(blocks.prototypeArg1?.fields?.VALUE?.[0]).toBe('distance?')
    expect(blocks.prototypeArg2?.shadow).toBe(true)
  }, 30000)

  it('connects numeric pen colour expressions from imported projects', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.blocks = {
      penColor: {
        opcode: 'pen_setPenColorToColor',
        topLevel: true,
        x: 32,
        y: 32,
        inputs: { COLOR: [3, 'rgbSum', [9, '#990000']] },
      },
      rgbSum: {
        opcode: 'operator_add',
        parent: 'penColor',
        inputs: { NUM1: [3, 'redPart', [4, 10]], NUM2: [3, 'bluePart', [4, 10]] },
      },
      redPart: {
        opcode: 'operator_multiply',
        parent: 'rgbSum',
        inputs: { NUM1: [1, [4, 150]], NUM2: [1, [4, 65536]] },
      },
      bluePart: {
        opcode: 'operator_multiply',
        parent: 'rgbSum',
        inputs: { NUM1: [1, [4, 150]], NUM2: [1, [4, 1]] },
      },
    }
    const sb3Path = join(artifactRoot, 'numeric-pen-colour-expression.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await currentPage.waitForFunction(() =>
      Boolean(window.__hikkakuEditorTest?.workspaceBlocks().rgbSum),
    )
    const looseRgbExpressions = await currentPage
      .locator(
        '.blocklyWorkspace .blocklyDraggable[data-id="rgbSum"], .blocklyWorkspace .blocklyDraggable[data-id="redPart"], .blocklyWorkspace .blocklyDraggable[data-id="bluePart"]',
      )
      .evaluateAll((nodes) => nodes.filter((node) => !node.closest('[data-id="penColor"]')).length)
    expect(looseRgbExpressions).toBe(0)
    const blocks = await currentPage.evaluate(() => window.__hikkakuEditorTest!.workspaceBlocks())
    expect(blocks.penColor?.inputs?.COLOR?.[1]).toBe('rgbSum')
    expect(blocks.rgbSum?.inputs?.NUM1?.[1]).toBe('redPart')
  }, 30000)

  it('rebuilds loaded value inputs as connected Blockly blocks instead of plain fields', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.variables.flipnow = ['flipnow?', 'false']
    sprite.lists.items = ['items', ['a']]
    sprite.blocks = {
      click: { opcode: 'event_whenthisspriteclicked', next: 'if', topLevel: true, x: 32, y: 32 },
      equalsList: {
        opcode: 'operator_equals',
        topLevel: true,
        x: 420,
        y: 32,
        inputs: { OPERAND1: [1, [13, 'items', 'items']], OPERAND2: [1, [10, 'a']] },
      },
      if: {
        opcode: 'control_if',
        parent: 'click',
        inputs: { CONDITION: [2, 'notCostume'], SUBSTACK: [2, 'setPrev'] },
      },
      notCostume: {
        opcode: 'operator_not',
        parent: 'if',
        inputs: { OPERAND: [2, 'equalsCostume'] },
      },
      equalsCostume: {
        opcode: 'operator_equals',
        parent: 'notCostume',
        inputs: { OPERAND1: [2, 'costumeMinusOne'], OPERAND2: [1, [4, '1']] },
      },
      costumeMinusOne: {
        opcode: 'operator_subtract',
        parent: 'equalsCostume',
        inputs: { NUM1: [2, 'costumeNumber'], NUM2: [1, [4, '1']] },
      },
      costumeNumber: {
        opcode: 'looks_costumenumbername',
        parent: 'costumeMinusOne',
        fields: { NUMBER_NAME: ['number'] },
      },
      setPrev: {
        opcode: 'data_setvariableto',
        parent: 'if',
        next: 'setFlag',
        fields: { VARIABLE: ['flip,prev,next', 'flipnow'] },
        inputs: { VALUE: [2, 'prevText'] },
      },
      prevText: { opcode: 'text', parent: 'setPrev', shadow: true, fields: { TEXT: ['prev'] } },
      setFlag: {
        opcode: 'data_setvariableto',
        parent: 'setPrev',
        next: 'switchCostume',
        fields: { VARIABLE: ['flipnow?', 'flipnow'] },
        inputs: { VALUE: [1, [10, 'true']] },
      },
      switchCostume: {
        opcode: 'looks_switchcostumeto',
        parent: 'setFlag',
        next: 'waitUntil',
        inputs: { COSTUME: [2, 'costumeMenu'] },
      },
      costumeMenu: {
        opcode: 'looks_costume',
        parent: 'switchCostume',
        shadow: true,
        fields: { COSTUME: ['costume1'] },
      },
      waitUntil: {
        opcode: 'control_wait_until',
        parent: 'switchCostume',
        next: 'broadcast',
        inputs: { CONDITION: [2, 'notFlag'] },
      },
      notFlag: {
        opcode: 'operator_not',
        parent: 'waitUntil',
        inputs: { OPERAND: [2, 'equalsFlag'] },
      },
      equalsFlag: {
        opcode: 'operator_equals',
        parent: 'notFlag',
        inputs: { OPERAND1: [2, 'flagVar'], OPERAND2: [1, [10, 'true']] },
      },
      flagVar: {
        opcode: 'data_variable',
        parent: 'equalsFlag',
        fields: { VARIABLE: ['flipnow?', 'flipnow'] },
      },
      broadcast: {
        opcode: 'event_broadcast',
        parent: 'waitUntil',
        inputs: { BROADCAST_INPUT: [2, 'broadcastMenu'] },
      },
      broadcastMenu: {
        opcode: 'event_broadcast_menu',
        parent: 'broadcast',
        shadow: true,
        fields: { BROADCAST_OPTION: ['frev', 'frev'] },
      },
    }
    const sb3Path = join(artifactRoot, 'nested-value-inputs.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await currentPage.waitForFunction(
      () =>
        window.__hikkakuEditorTest?.workspaceConnections?.().equalsCostume?.OPERAND1 ===
        'costumeMinusOne',
    )
    const connections = await currentPage.evaluate(() =>
      window.__hikkakuEditorTest!.workspaceConnections(),
    )
    expect(connections.equalsCostume?.OPERAND1).toBe('costumeMinusOne')
    expect(connections.costumeMinusOne?.NUM1).toBe('costumeNumber')
    expect(connections.switchCostume?.COSTUME).toBe('costumeMenu')
    expect(connections.broadcast?.BROADCAST_INPUT).toBe('broadcastMenu')
    const blocks = await currentPage.evaluate(() => window.__hikkakuEditorTest!.workspaceBlocks())
    expect(typeof blocks.equalsList?.inputs?.OPERAND1?.[1]).toBe('string')
    const listReporterId = blocks.equalsList?.inputs?.OPERAND1?.[1] as string
    expect(blocks[listReporterId]?.opcode).toBe('data_listcontents')
  }, 30000)

  it('keeps Scratch broadcast literals from imported projects as broadcast menu shadows', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const fixturePath = join(root, '..', '..', '..', 'Scratch Week Comics (FEATURED).sb3')
    expect(existsSync(fixturePath)).toBe(true)
    await currentPage.getByTestId('project-file-input').setInputFiles(fixturePath)
    await currentPage.getByTestId('target-card-Page2').click()
    await currentPage.waitForFunction(() => {
      const blocks = window.__hikkakuEditorTest?.workspaceBlocks?.() ?? {}
      return Object.values(blocks).some(
        (block) =>
          block.opcode === 'event_broadcast' && block.inputs?.BROADCAST_INPUT?.[1]?.[1] === 'npage',
      )
    })
    const broadcast = await currentPage.evaluate(() => {
      const blocks = window.__hikkakuEditorTest!.workspaceBlocks()
      return Object.values(blocks).find(
        (block) =>
          block.opcode === 'event_broadcast' && block.inputs?.BROADCAST_INPUT?.[1]?.[1] === 'npage',
      )
    })
    expect(broadcast?.inputs?.BROADCAST_INPUT).toEqual([1, [11, 'npage', '?JrUh]BTyiuj,KuW6bEF']])
    const variableCompare = await currentPage.evaluate(() => {
      const blocks = window.__hikkakuEditorTest!.workspaceBlocks()
      return Object.values(blocks).find((block) => {
        const input = block.inputs?.OPERAND1
        if (input?.[1]?.[1] === 'flipnow?') return true
        const childId = typeof input?.[1] === 'string' ? input[1] : undefined
        return childId
          ? blocks[childId]?.opcode === 'data_variable' &&
              blocks[childId]?.fields?.VARIABLE?.[0] === 'flipnow?'
          : false
      })
    })
    expect(variableCompare).toBeTruthy()
    const variableFieldClasses = await currentPage.evaluate(() => {
      return [...document.querySelectorAll('g.operator_equals text')]
        .filter((node) => node.textContent?.trim() === 'flipnow?')
        .map((node) => node.parentElement?.getAttribute('class') ?? '')
    })
    expect(variableFieldClasses).toContain('blocklyLabelField')
    expect(
      variableFieldClasses.some((className) => className.includes('blocklyTextInputField')),
    ).toBe(false)
  }, 30000)

  it('does not leave duplicate literal reporter blocks floating after importing nested inputs', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const fixturePath = join(root, '..', '..', '..', 'Utah Teapot by Codex.sb3')
    expect(existsSync(fixturePath)).toBe(true)
    await currentPage.getByTestId('project-file-input').setInputFiles(fixturePath)
    await currentPage.getByTestId('target-card-renderer').click()
    await currentPage.waitForFunction(() => {
      const blocks = window.__hikkakuEditorTest?.workspaceBlocks?.() ?? {}
      return Object.values(blocks).some((block) => block.opcode === 'control_for_each')
    })

    const looseReporters = await currentPage.evaluate(() => {
      const blocks = window.__hikkakuEditorTest!.workspaceBlocks()
      return Object.values(blocks)
        .filter(
          (block) =>
            block.topLevel &&
            (block.opcode === 'data_variable' || block.opcode === 'data_listcontents'),
        )
        .map((block) => block.fields?.VARIABLE?.[0] ?? block.fields?.LIST?.[0] ?? block.opcode)
    })
    expect(looseReporters).toEqual([])
    const penColorState = await currentPage.evaluate(() => {
      const blocks = window.__hikkakuEditorTest!.workspaceBlocks()
      const penColorBlock = Object.values(blocks).find(
        (block) => block.opcode === 'pen_setPenColorToColor',
      )
      const looseColorLiterals = Object.values(blocks)
        .filter(
          (block) =>
            block.topLevel && (block.opcode === 'text' || block.opcode === 'colour_picker'),
        )
        .map((block) => block.fields?.TEXT?.[0] ?? block.fields?.COLOUR?.[0] ?? block.opcode)
      return { input: penColorBlock?.inputs?.COLOR, looseColorLiterals }
    })
    expect(penColorState.input).toEqual([1, [9, '#f97316']])
    expect(penColorState.looseColorLiterals).not.toContain('#f97316')
  }, 30000)

  it('loads a large Rubik project workspace without timing out', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const fixturePath = join(root, '..', '..', '..', 'ルービックキューブ.sb3')
    expect(existsSync(fixturePath)).toBe(true)
    await currentPage.getByTestId('project-file-input').setInputFiles(fixturePath)
    await currentPage.getByTestId('target-card-renderer').click()
    await currentPage.waitForFunction(
      () => {
        const blocks = window.__hikkakuEditorTest?.workspaceBlocks?.() ?? {}
        return Object.keys(blocks).length >= 1000
      },
      null,
      { timeout: 15000 },
    )
    const { blockCount, penTransparency } = await currentPage.evaluate(() => {
      const blocks = window.__hikkakuEditorTest!.workspaceBlocks()
      const penTransparency = Object.values(blocks).find(
        (block) =>
          block.opcode === 'pen_setPenColorParamTo' &&
          block.inputs?.VALUE?.[1]?.[1] === 'edgeTransparency',
      )
      return { blockCount: Object.keys(blocks).length, penTransparency }
    })
    expect(blockCount).toBeGreaterThanOrEqual(1000)
    expect(penTransparency).toBeTruthy()
  }, 30000)

  it('roundtrips Scratch-compatible value shadows and keeps direct dropdowns as fields', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.variables.score = ['score', 0]
    sprite.lists.items = ['items', []]
    sprite.blocks = {
      move: {
        opcode: 'motion_movesteps',
        topLevel: true,
        x: 32,
        y: 32,
        inputs: { STEPS: [1, [4, '10']] },
      },
      say: {
        opcode: 'looks_sayforsecs',
        topLevel: true,
        x: 32,
        y: 96,
        inputs: { MESSAGE: [1, [10, 'Hello!']], SECS: [1, [4, '2']] },
      },
      touchColor: {
        opcode: 'sensing_touchingcolor',
        topLevel: true,
        x: 32,
        y: 168,
        inputs: { COLOR: [1, [9, '#4c97ff']] },
      },
      equals: {
        opcode: 'operator_equals',
        topLevel: true,
        x: 32,
        y: 240,
        inputs: { OPERAND1: [1, [10, '']], OPERAND2: [1, [10, '50']] },
      },
      waitUntil: { opcode: 'control_wait_until', topLevel: true, x: 32, y: 312, inputs: {} },
      setScore: {
        opcode: 'data_setvariableto',
        topLevel: true,
        x: 300,
        y: 32,
        fields: { VARIABLE: ['score', 'score'] },
        inputs: { VALUE: [1, [10, '0']] },
      },
      addItem: {
        opcode: 'data_addtolist',
        topLevel: true,
        x: 300,
        y: 96,
        fields: { LIST: ['items', 'items'] },
        inputs: { ITEM: [1, [10, 'thing']] },
      },
      rotation: {
        opcode: 'motion_setrotationstyle',
        topLevel: true,
        x: 300,
        y: 168,
        fields: { STYLE: ['left-right'] },
      },
      glide: {
        opcode: 'motion_glideto',
        topLevel: true,
        x: 560,
        y: 32,
        inputs: { SECS: [1, [4, '1']], TO: [1, 'glideMenu'] },
      },
      glideMenu: {
        opcode: 'motion_glideto_menu',
        parent: 'glide',
        shadow: true,
        fields: { TO: ['_random_'] },
      },
      distance: {
        opcode: 'sensing_distanceto',
        topLevel: true,
        x: 560,
        y: 96,
        inputs: { DISTANCETOMENU: [1, 'distanceMenu'] },
      },
      distanceMenu: {
        opcode: 'sensing_distancetomenu',
        parent: 'distance',
        shadow: true,
        fields: { DISTANCETOMENU: ['_mouse_'] },
      },
      key: {
        opcode: 'sensing_keypressed',
        topLevel: true,
        x: 560,
        y: 168,
        inputs: { KEY_OPTION: [1, 'keyMenu'] },
      },
      keyMenu: {
        opcode: 'sensing_keyoptions',
        parent: 'key',
        shadow: true,
        fields: { KEY_OPTION: ['space'] },
      },
    }
    const sb3Path = join(artifactRoot, 'scratch-value-shadow-roundtrip.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await currentPage.waitForFunction(
      () => window.__hikkakuEditorTest?.workspaceBlocks?.().move?.opcode === 'motion_movesteps',
    )
    const blocks = await currentPage.evaluate(() => window.__hikkakuEditorTest!.workspaceBlocks())
    expect(blocks.move?.inputs?.STEPS).toEqual([1, [4, '10']])
    expect(blocks.say?.inputs?.MESSAGE).toEqual([1, [10, 'Hello!']])
    expect(blocks.say?.inputs?.SECS).toEqual([1, [4, '2']])
    expect(blocks.touchColor?.inputs?.COLOR).toEqual([1, [9, '#4c97ff']])
    expect(blocks.equals?.inputs?.OPERAND1).toEqual([1, [10, '']])
    expect(blocks.waitUntil?.inputs?.CONDITION).toBeUndefined()
    expect(blocks.setScore?.inputs?.VALUE).toEqual([1, [10, '0']])
    expect(blocks.addItem?.inputs?.ITEM).toEqual([1, [10, 'thing']])
    expect(blocks.rotation?.fields?.STYLE).toEqual(['left-right'])
    expect(blocks.rotation?.inputs?.STYLE).toBeUndefined()
    expect(blocks.glide?.inputs?.TO).toEqual([1, 'glideMenu'])
    expect(blocks.glideMenu?.opcode).toBe('motion_glideto_menu')
    expect(blocks.distance?.inputs?.DISTANCETOMENU).toEqual([1, 'distanceMenu'])
    expect(blocks.distanceMenu?.opcode).toBe('sensing_distancetomenu')
    expect(blocks.key?.inputs?.KEY_OPTION).toEqual([1, 'keyMenu'])
    expect(blocks.keyMenu?.opcode).toBe('sensing_keyoptions')
  }, 30000)

  it('runs a stack when a workspace block is clicked with the worker runtime attached', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.x = 0
    sprite.y = 0
    sprite.blocks = {
      move: {
        opcode: 'motion_movesteps',
        topLevel: true,
        x: 96,
        y: 96,
        inputs: { STEPS: [1, [4, '10']] },
      },
    }
    const sb3Path = join(artifactRoot, 'workspace-block-click-runs.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    await currentPage.waitForFunction(
      () => window.__hikkakuEditorTest?.workspaceBlocks?.().move?.opcode === 'motion_movesteps',
    )
    await currentPage
      .locator('.blocklyWorkspace .blocklyDraggable[data-id="move"] .blocklyPath')
      .first()
      .click({ position: { x: 12, y: 12 } })
    await waitForSnapshot(currentPage, (state) => selectedTarget(state).x === 10)
  }, 30000)

  it('starts when-this-sprite-clicked hats from a stage click', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    const project = createDefaultProject()
    const sprite = project.targets[1]!
    sprite.costumes = [
      { name: 'fallback', dataFormat: 'svg', rotationCenterX: 48, rotationCenterY: 48 },
    ]
    sprite.variables.hit = ['hit', 0]
    sprite.blocks = {
      clickHat: {
        opcode: 'event_whenthisspriteclicked',
        next: 'setHit',
        topLevel: true,
        x: 32,
        y: 32,
      },
      setHit: {
        opcode: 'data_setvariableto',
        parent: 'clickHat',
        fields: { VARIABLE: ['hit', 'hit'] },
        inputs: { VALUE: [1, [4, '1']] },
      },
    }
    const sb3Path = join(artifactRoot, 'sprite-click-hat.sb3')
    writeFileSync(sb3Path, zipSync({ 'project.json': strToU8(JSON.stringify(project)) }))

    await currentPage.getByTestId('project-file-input').setInputFiles(sb3Path)
    const stage = currentPage.getByTestId('stage-canvas')
    await stage.click({ position: { x: 280, y: 140 } })
    expect(selectedTarget(await snapshot(currentPage)).variables.hit?.[1]).toBe(0)
    await stage.click({ position: { x: 240, y: 180 } })
    await waitForSnapshot(currentPage, (state) => selectedTarget(state).variables.hit?.[1] === '1')
  }, 30000)

  it('reorders sprites, costumes, and sounds through browser drag and drop', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByLabel('Choose sprite').click()
    await currentPage.getByTestId('library-item-Abby').click()
    await waitForSnapshot(currentPage, (state) => spriteNames(state).includes('Abby'))
    await dragTestId(currentPage, 'target-card-Abby', 'target-card-Sprite1')
    await waitForSnapshot(currentPage, (state) => spriteNames(state)[0] === 'Abby')

    await currentPage.getByTestId('target-card-Sprite1').click()
    await currentPage.getByTestId('main-tab-costumes').click()
    await currentPage.getByLabel('Add costume').click()
    await waitForSnapshot(currentPage, (state) => selectedTarget(state).costumes.length >= 2)
    await dragTestId(currentPage, 'costume-card-1', 'costume-card-0')
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).costumes[0]?.name === 'costume2',
    )

    await currentPage.getByTestId('asset-tab-sounds').click()
    await currentPage.getByLabel('Add sound').click()
    await currentPage.getByLabel('Add sound').click()
    await waitForSnapshot(currentPage, (state) => selectedTarget(state).sounds.length >= 2)
    await dragTestId(currentPage, 'sound-card-1', 'sound-card-0')
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).sounds[0]?.name === 'sound2',
    )
  }, 30000)

  it('draws shapes only after a drag in vector and bitmap modes', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('main-tab-costumes').click()
    const surface = currentPage.getByTestId('costume-paint-surface')
    const box = await surface.boundingBox()
    if (!box) throw new Error('Missing paint surface bounds')
    const x = box.x + box.width / 2
    const y = box.y + box.height / 2
    const costumeId = async () => selectedTarget(await snapshot(currentPage)).costumes[0]?.md5ext
    const gesture = async (dx: number, dy: number) => {
      await currentPage.mouse.move(x, y)
      await currentPage.mouse.down()
      if (dx || dy) await currentPage.mouse.move(x + dx, y + dy, { steps: 3 })
      await currentPage.mouse.up()
    }

    for (const tool of ['rect', 'oval', 'line']) {
      await currentPage.getByTestId(`vector-shape-${tool}`).last().click()
      const before = await costumeId()
      await gesture(0, 0)
      await gesture(0.1, 0.1)
      await currentPage.waitForTimeout(150)
      expect(await costumeId()).toBe(before)
      expect(await currentPage.getByTestId(`vector-shape-${tool}`).last().getAttribute('class')).toContain('bg-[#8d5de8]')
      await gesture(50, 30)
      await waitForSnapshot(currentPage, (state) => selectedTarget(state).costumes[0]?.md5ext !== before)
      expect(await currentPage.getByTestId('vector-shape-select').last().getAttribute('class')).toContain('bg-[#8d5de8]')
      await surface.getByLabel('Resize selected vector object se').waitFor({ state: 'visible' })
    }

    await currentPage.getByRole('button', { name: 'ビットマップに変換' }).click()
    const canvas = currentPage.getByTestId('bitmap-editor-canvas')
    await canvas.waitFor({ state: 'visible' })
    await waitForSnapshot(currentPage, (state) => selectedTarget(state).costumes[0]?.dataFormat === 'png')
    await currentPage.waitForTimeout(500)
    const pixels = () => canvas.evaluate((element: HTMLCanvasElement) => element.toDataURL())
    for (const tool of ['rect', 'oval', 'line']) {
      await currentPage.waitForTimeout(500)
      await currentPage.getByTestId(`bitmap-tool-${tool}`).click()
      const before = await costumeId()
      const beforePixels = await pixels()
      await gesture(0, 0)
      await gesture(0.1, 0.1)
      await currentPage.waitForTimeout(150)
      expect(await pixels()).toBe(beforePixels)
      expect(await costumeId()).toBe(before)
      expect(await currentPage.getByTestId(`bitmap-tool-${tool}`).getAttribute('class')).toContain('bg-[#8d5de8]')
      await gesture(50, 30)
      await waitForSnapshot(currentPage, (state) => selectedTarget(state).costumes[0]?.md5ext !== before)
      expect(await currentPage.getByTestId('bitmap-tool-select').getAttribute('class')).toContain('bg-[#8d5de8]')
      await currentPage.getByTestId('bitmap-selection').waitFor({ state: 'visible' })
    }
  }, 30000)

  it('exercises deep paint and sound operations in the browser', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByTestId('main-tab-costumes').click()
    await currentPage.getByTestId('vector-shape-rect').last().click()
    await currentPage.getByTestId('save-vector-costume').click()
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).costumes[0]?.dataFormat === 'svg',
    )
    const vectorCostume = selectedTarget(await snapshot(currentPage)).costumes[0]
    expect(vectorCostume.md5ext?.endsWith('.svg')).toBe(true)

    await currentPage.getByRole('button', { name: 'ビットマップに変換' }).click()
    await currentPage.getByTestId('bitmap-tool-brush').click()
    const canvas = currentPage.getByTestId('bitmap-editor-canvas')
    const box = await canvas.boundingBox()
    if (!box) throw new Error('Missing bitmap editor canvas bounds')
    await currentPage.mouse.move(box.x + 32, box.y + 32)
    await currentPage.mouse.down()
    await currentPage.mouse.move(box.x + 150, box.y + 96, { steps: 8 })
    await currentPage.mouse.up()
    await currentPage.getByTestId('save-bitmap-costume').click()
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).costumes[0]?.dataFormat === 'png',
    )
    const bitmapCostume = selectedTarget(await snapshot(currentPage)).costumes[0]
    expect(bitmapCostume.md5ext?.endsWith('.png')).toBe(true)

    await currentPage.getByTestId('asset-tab-sounds').click()
    await currentPage.getByTestId('generate-tone').click()
    await waitForSnapshot(
      currentPage,
      (state) => (selectedTarget(state).sounds[0]?.sampleCount ?? 0) > 0,
    )
    const toneSamples = selectedTarget(await snapshot(currentPage)).sounds[0]?.sampleCount ?? 0
    await currentPage.getByTestId('sound-effect-reverse').click()
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).sounds[0]?.sampleCount === toneSamples,
    )
    await currentPage.getByTestId('sound-effect-louder').click()
    await waitForSnapshot(
      currentPage,
      (state) => selectedTarget(state).sounds[0]?.sampleCount === toneSamples,
    )
    await currentPage.getByTestId('sound-effect-faster').click()
    await waitForSnapshot(
      currentPage,
      (state) => (selectedTarget(state).sounds[0]?.sampleCount ?? toneSamples) < toneSamples,
    )
  }, 30000)

  it('closes library modals with escape and browser back', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByTestId('open-sprite-library').click()
    await expectVisibleDialog(currentPage, 'sprite library')
    await currentPage.keyboard.press('Escape')
    await waitForNoDialogs(currentPage)

    await currentPage.getByTestId('open-sprite-library').click()
    await expectVisibleDialog(currentPage, 'sprite library')
    await currentPage.goBack({ waitUntil: 'networkidle' })
    await waitForNoDialogs(currentPage)

    await currentPage.getByTestId('open-sprite-library').click()
    await expectVisibleDialog(currentPage, 'sprite library')
    await currentPage.getByLabel('Search library').fill('Robot')
    await currentPage.getByTestId('library-item-Robot').click()
    await waitForSnapshot(currentPage, (state) =>
      spriteNames(state).some((name) => name.includes('Robot')),
    )
  }, 30000)

  it('shows the requested library category instead of stale costume items', async () => {
    const currentPage = requirePage()
    await currentPage.setViewportSize({ width: 1280, height: 800 })
    await currentPage.goto(baseUrl, { waitUntil: 'networkidle' })
    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })

    await currentPage.getByTestId('main-tab-sounds').click()
    await currentPage.getByTestId('open-sound-library').click()
    await expectVisibleDialog(currentPage, 'sound library')
    await currentPage.getByTestId('library-item-A Bass').waitFor({ state: 'visible' })
    expect(await currentPage.getByTestId('library-item-Abby-a').count()).toBe(0)
    await currentPage.keyboard.press('Escape')
    await waitForNoDialogs(currentPage)

    await currentPage.getByTestId('main-tab-code').click()
    await currentPage.getByTestId('open-extension-library').click()
    await expectVisibleDialog(currentPage, 'extension library')
    await currentPage.getByTestId('library-item-Pen').waitFor({ state: 'visible' })
    expect(await currentPage.getByTestId('library-item-Abby-a').count()).toBe(0)
    await currentPage.keyboard.press('Escape')
    await waitForNoDialogs(currentPage)
  }, 30000)
})

const requirePage = (): Page => {
  if (!page) throw new Error('Browser page was not initialized')
  return page
}

const getFreePort = (): Promise<number> =>
  new Promise((resolve, reject) => {
    const probe = createServer()
    probe.once('error', reject)
    probe.listen(0, '127.0.0.1', () => {
      const address = probe.address()
      const port = typeof address === 'object' && address !== null ? address.port : 0
      probe.close((closeError) => {
        if (closeError) reject(closeError)
        else if (!port) reject(new Error('Failed to acquire a free loopback port from the OS'))
        else resolve(port)
      })
    })
  })

const describeSpawnedServer = (): string => {
  const exit = serverExit ? `exit code=${serverExit.code} signal=${serverExit.signal}` : 'no exit event'
  const spawnError = serverSpawnError ? ` spawn error=${serverSpawnError.message}` : ''
  const tail = serverOutput.trim().slice(-2000)
  return `preview port=${previewPort} url=${baseUrl} ${exit}${spawnError}\nserver output:\n${tail}`
}

const waitForServer = async (
  target: ChildProcessWithoutNullStreams,
  url: string,
): Promise<void> => {
  const started = Date.now()
  while (Date.now() - started < 15000) {
    if (serverSpawnError) {
      throw new Error(`Vite preview process failed to spawn. ${describeSpawnedServer()}`)
    }
    if (target.exitCode !== null || serverExit !== null) {
      throw new Error(
        `Vite preview process exited before becoming ready (stale servers on other ports are left untouched). ${describeSpawnedServer()}`,
      )
    }
    try {
      const response = await fetch(url)
      if (response.ok) {
        if (target.exitCode !== null || serverExit !== null) {
          throw new Error(
            `Vite preview process exited right after responding. ${describeSpawnedServer()}`,
          )
        }
        return
      }
    } catch {
      if (serverSpawnError || target.exitCode !== null || serverExit !== null) {
        throw new Error(
          `Vite preview process is gone while waiting for ${url}. ${describeSpawnedServer()}`,
        )
      }
      await new Promise((resolve) => setTimeout(resolve, 100))
      continue
    }
    await new Promise((resolve) => setTimeout(resolve, 100))
  }
  throw new Error(`Timed out waiting for Vite preview server. ${describeSpawnedServer()}`)
}

const snapshot = async (targetPage: Page): Promise<EditorSnapshot> =>
  targetPage.evaluate(() => {
    const api = (window as unknown as { __hikkakuEditorTest?: { snapshot: () => EditorSnapshot } })
      .__hikkakuEditorTest
    if (!api) throw new Error('Missing __hikkakuEditorTest API')
    return api.snapshot()
  })

const selectedTab = async (targetPage: Page): Promise<string> =>
  targetPage.evaluate(() => {
    const api = (window as unknown as { __hikkakuEditorTest?: { selectedTab: () => string } })
      .__hikkakuEditorTest
    if (!api) throw new Error('Missing __hikkakuEditorTest API')
    return api.selectedTab()
  })

const editorStatus = async (targetPage: Page): Promise<string> =>
  targetPage.evaluate(() => {
    const api = (window as unknown as { __hikkakuEditorTest?: { status: () => string } })
      .__hikkakuEditorTest
    if (!api) throw new Error('Missing __hikkakuEditorTest API')
    return api.status()
  })

const waitForSnapshot = async (
  targetPage: Page,
  predicate: (state: EditorSnapshot) => boolean,
): Promise<void> => {
  const started = Date.now()
  while (Date.now() - started < 5000) {
    if (predicate(await snapshot(targetPage))) return
    await new Promise((resolve) => setTimeout(resolve, 50))
  }
  throw new Error(
    `Timed out waiting for editor snapshot. Last state: ${JSON.stringify(await snapshot(targetPage))}`,
  )
}

const waitForStatus = async (
  targetPage: Page,
  predicate: (status: string) => boolean,
): Promise<void> => {
  const started = Date.now()
  while (Date.now() - started < 5000) {
    const value = await targetPage.evaluate(() => {
      const api = (window as unknown as { __hikkakuEditorTest?: { status: () => string } })
        .__hikkakuEditorTest
      if (!api) throw new Error('Missing __hikkakuEditorTest API')
      return api.status()
    })
    if (predicate(value)) return
    await new Promise((resolve) => setTimeout(resolve, 50))
  }
  throw new Error('Timed out waiting for editor status')
}

const expectVisibleDialog = async (targetPage: Page, name: string): Promise<void> => {
  const dialog = targetPage.getByRole('dialog', { name })
  await dialog.waitFor({ state: 'visible' })
  expect(await dialog.count()).toBe(1)
}

const waitForNoDialogs = async (targetPage: Page): Promise<void> => {
  const started = Date.now()
  while (Date.now() - started < 5000) {
    if ((await pageDialogCount(targetPage)) === 0) return
    await new Promise((resolve) => setTimeout(resolve, 50))
  }
  throw new Error('Timed out waiting for dialogs to close')
}

const pageDialogCount = (targetPage: Page): Promise<number> =>
  targetPage.getByRole('dialog').count()

const nonWhiteStagePixelCount = async (targetPage: Page): Promise<number> => {
  const { data } = await screenshotStagePixels(targetPage)
  return countNonWhitePixels(data)
}

const stageCanvasMetrics = async (targetPage: Page): Promise<StageCanvasMetrics> => {
  const geometry = await targetPage.getByTestId('stage-canvas').evaluate((canvas) => {
    const stage = canvas as HTMLCanvasElement
    const rect = stage.getBoundingClientRect()
    return {
      backingWidth: stage.width,
      backingHeight: stage.height,
      clientWidth: rect.width,
      clientHeight: rect.height,
      aspect: rect.width / Math.max(1, rect.height),
    }
  })
  const { data } = await screenshotStagePixels(targetPage)
  return { ...geometry, nonWhitePixels: countNonWhitePixels(data) }
}

// Non-destructive readback: Playwright's element screenshot goes through the
// compositor (CDP Page.captureScreenshot) and never calls stage.getContext(),
// so it stays valid after transferControlToOffscreen().
const screenshotStagePixels = async (
  targetPage: Page,
): Promise<{ width: number; height: number; data: Buffer }> => {
  const png = await targetPage.getByTestId('stage-canvas').screenshot({ type: 'png' })
  return decodePng(png)
}

const countNonWhitePixels = (data: Buffer | Uint8Array): number => {
  let count = 0
  for (let index = 0; index < data.length; index += 4) {
    const alpha = data[index + 3] ?? 0
    const red = data[index] ?? 255
    const green = data[index + 1] ?? 255
    const blue = data[index + 2] ?? 255
    if (alpha > 0 && (red < 245 || green < 245 || blue < 245)) count += 1
  }
  return count
}

const decodePng = (png: Buffer | Uint8Array): { width: number; height: number; data: Buffer } => {
  const bytes = Buffer.from(png)
  const signature = Buffer.from([137, 80, 78, 71, 13, 10, 26, 10])
  if (!bytes.subarray(0, 8).equals(signature)) throw new Error('Not a PNG screenshot')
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
    if (dataEnd + 4 > bytes.length) throw new Error('Truncated PNG screenshot')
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
  if (width === 0 || height === 0) throw new Error('Missing PNG image header')
  if (bitDepth !== 8 || (colorType !== 2 && colorType !== 6)) {
    throw new Error(`Unsupported PNG screenshot format (depth=${bitDepth}, color=${colorType})`)
  }
  const channels = colorType === 6 ? 4 : 3
  const raw = inflateSync(Buffer.concat(idatParts))
  const stride = width * channels
  const rgba = Buffer.alloc(width * height * 4)
  let rawOffset = 0
  let previous = Buffer.alloc(stride, 0)
  for (let y = 0; y < height; y += 1) {
    const filter = raw[rawOffset] ?? 0
    rawOffset += 1
    const current = Buffer.from(raw.subarray(rawOffset, rawOffset + stride))
    if (current.length !== stride) throw new Error('Truncated PNG scanline')
    rawOffset += stride
    for (let x = 0; x < stride; x += 1) {
      const a = x >= channels ? (current[x - channels] ?? 0) : 0
      const b = previous[x] ?? 0
      const c = x >= channels ? (previous[x - channels] ?? 0) : 0
      const currentByte = current[x] ?? 0
      if (filter === 1) current[x] = (currentByte + a) & 0xff
      else if (filter === 2) current[x] = (currentByte + b) & 0xff
      else if (filter === 3) current[x] = (currentByte + ((a + b) >> 1)) & 0xff
      else if (filter === 4) {
        const p = a + b - c
        const pa = Math.abs(p - a)
        const pb = Math.abs(p - b)
        const pc = Math.abs(p - c)
        const predictor = pa <= pb && pa <= pc ? a : pb <= pc ? b : c
        current[x] = (currentByte + predictor) & 0xff
      }
    }
    for (let x = 0; x < width; x += 1) {
      const source = x * channels
      const target = (y * width + x) * 4
      rgba[target] = current[source] ?? 0
      rgba[target + 1] = current[source + 1] ?? 0
      rgba[target + 2] = current[source + 2] ?? 0
      rgba[target + 3] = channels === 4 ? (current[source + 3] ?? 255) : 255
    }
    previous = current
  }
  return { width, height, data: rgba }
}

const rubikTransparencyMetrics = async (
  targetPage: Page,
): Promise<{
  nonWhitePixels: number
  greenPixels: number
  variedGreenRatio: number
  greenAverageDeviation: number
}> => {
  const { data } = await screenshotStagePixels(targetPage)
  let nonWhitePixels = 0
  let greenPixels = 0
  let variedGreenPixels = 0
  let greenDeviation = 0
  for (let index = 0; index < data.length; index += 4) {
    const red = data[index] ?? 255
    const green = data[index + 1] ?? 255
    const blue = data[index + 2] ?? 255
    const alpha = data[index + 3] ?? 0
    if (alpha > 0 && (red < 245 || green < 245 || blue < 245)) nonWhitePixels += 1
    if (green > 120 && red < 120 && blue < 140) {
      greenPixels += 1
      const deviation = Math.abs(red - 34) + Math.abs(green - 197) + Math.abs(blue - 94)
      greenDeviation += deviation
      if (deviation > 45) variedGreenPixels += 1
    }
  }
  return {
    nonWhitePixels,
    greenPixels,
    variedGreenRatio: greenPixels > 0 ? variedGreenPixels / greenPixels : 0,
    greenAverageDeviation: greenPixels > 0 ? greenDeviation / greenPixels : 0,
  }
}

const expectStageMatrix = async (targetPage: Page): Promise<void> => {
  const metrics = await stageCanvasMetrics(targetPage)
  expect(metrics.backingWidth).toBe(480)
  expect(metrics.backingHeight).toBe(360)
  expect(Math.abs(metrics.aspect - 4 / 3)).toBeLessThan(0.03)
  expect(metrics.nonWhitePixels).toBeGreaterThan(25)
}

const dragTestId = async (
  targetPage: Page,
  fromTestId: string,
  toTestId: string,
): Promise<void> => {
  await targetPage.evaluate(
    ({ fromTestId, toTestId }) => {
      const find = (testId: string): HTMLElement => {
        const element = document.querySelector(`[data-testid="${CSS.escape(testId)}"]`)
        if (!(element instanceof HTMLElement)) throw new Error(`Missing drag element ${testId}`)
        return element
      }
      const dataTransfer = new DataTransfer()
      const from = find(fromTestId)
      const to = find(toTestId)
      from.dispatchEvent(
        new DragEvent('dragstart', { bubbles: true, cancelable: true, dataTransfer }),
      )
      to.dispatchEvent(new DragEvent('dragover', { bubbles: true, cancelable: true, dataTransfer }))
      to.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer }))
      from.dispatchEvent(
        new DragEvent('dragend', { bubbles: true, cancelable: true, dataTransfer }),
      )
    },
    { fromTestId, toTestId },
  )
}

const spriteNames = (state: EditorSnapshot): string[] =>
  state.project.targets
    .filter((target) => !target.isStage && !target.isClone)
    .map((target) => target.name)

const selectedTarget = (state: EditorSnapshot): EditorTarget => {
  const target = state.project.targets.find(
    (candidate) =>
      candidate.id === state.selectedTargetId || candidate.name === state.selectedTargetId,
  )
  if (!target) throw new Error(`Missing selected target ${state.selectedTargetId}`)
  return target
}

interface EditorSnapshot {
  selectedTargetId: string
  project: {
    targets: EditorTarget[]
  }
}

interface EditorTarget {
  id?: string
  name: string
  isStage: boolean
  isClone?: boolean
  x?: number
  y?: number
  variables: Record<string, [string, unknown]>
  blocks: Record<string, EditorBlock>
  costumes: EditorCostume[]
  sounds: EditorSound[]
}

interface EditorBlock {
  opcode: string
  inputs?: Record<string, unknown>
  fields?: Record<string, unknown>
}

interface EditorCostume {
  name: string
  md5ext?: string
  dataFormat?: string
}

interface EditorSound {
  name: string
  md5ext?: string
  dataFormat?: string
  sampleCount?: number
}

interface StageCanvasMetrics {
  backingWidth: number
  backingHeight: number
  clientWidth: number
  clientHeight: number
  aspect: number
  nonWhitePixels: number
}
