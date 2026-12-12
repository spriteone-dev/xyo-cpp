import { afterAll, beforeAll, describe, expect, it } from 'bun:test'
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const port = 4181
const base = `http://127.0.0.1:${port}`
let server: ChildProcessWithoutNullStreams | undefined
let browser: Browser | undefined
let page: Page | undefined
const diagnostics: string[] = []

describe('renderPlayer and header extension slots', () => {
  beforeAll(async () => {
    server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', String(port), '--strictPort'], {
      cwd: root,
      stdio: 'pipe',
    })
    let ready = false
    for (let attempt = 0; attempt < 100; attempt += 1) {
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
    page.on('pageerror', (error) => diagnostics.push(`pageerror: ${error.message}`))
    page.on('console', (message) => {
      if (message.type() === 'error' && !message.text().includes('Failed to load resource')) {
        diagnostics.push(`console: ${message.text()}`)
      }
    })
    await page.goto(`${base}/test/player-header-fixture.html`, { waitUntil: 'networkidle' })
  }, 60000)

  afterAll(async () => {
    await page?.close()
    await browser?.close()
    server?.kill()
  })

  it('mounts renderPlayer with data-editor-root, seeInside, headerRight, project loading, controls, and clean unmount', async () => {
    const currentPage = page!
    await currentPage.evaluate(() => window.__playerHeaderTest!.mountPlayer())

    const playerRoot = currentPage.getByTestId('xyo-player-root')
    await playerRoot.waitFor({ state: 'visible' })
    expect(await playerRoot.getAttribute('data-editor-root')).not.toBeNull()

    await currentPage.getByTestId('stage-canvas').waitFor({ state: 'visible' })
    await currentPage.getByTestId('stage-fps').waitFor({ state: 'visible' })
    await currentPage.getByTestId('custom-player-right').waitFor({ state: 'visible' })

    await currentPage.evaluate(() => window.__playerHeaderTest!.loadSampleProject())
    await currentPage.getByRole('button', { name: 'score monitor' }).waitFor({ state: 'visible' })

    await currentPage.getByRole('button', { name: 'Green flag' }).click()
    await currentPage.getByRole('button', { name: 'Pause' }).click()
    await currentPage.getByRole('button', { name: 'Stop all' }).click()

    await currentPage.getByRole('button', { name: 'See Inside' }).click()
    expect(await currentPage.evaluate(() => window.__playerHeaderTest!.seeInsideClicks())).toBe(1)

    await currentPage.getByRole('button', { name: 'Fullscreen' }).click()
    await currentPage.getByRole('button', { name: 'Exit fullscreen' }).click()

    await currentPage.evaluate(() => window.__playerHeaderTest!.unmountPlayer())
    await playerRoot.waitFor({ state: 'detached' })

    const events = await currentPage.evaluate(() => window.__playerHeaderTest!.events)
    expect(events).toContain('player-headerRight-mount')
    expect(events).toContain('player-headerRight-cleanup')
  }, 30000)

  it('mounts header.center and header.actions in Editor, updates via updateHeader without remounting center, and cleans up on unmount', async () => {
    const currentPage = page!
    await currentPage.evaluate(() => {
      window.__playerHeaderTest!.events.length = 0
      window.__playerHeaderTest!.mountEditorWithSlots()
    })

    await currentPage.getByTestId('header-center-slot').waitFor({ state: 'visible' })
    await currentPage.getByTestId('header-actions-slot').waitFor({ state: 'visible' })
    await currentPage.getByTestId('host-title-input').waitFor({ state: 'visible' })
    await currentPage.getByTestId('host-save-btn').waitFor({ state: 'visible' })

    await currentPage.evaluate(() => window.__playerHeaderTest!.updateHeaderActions())
    await currentPage.getByTestId('host-share-btn').waitFor({ state: 'visible' })

    const midEvents = await currentPage.evaluate(() => [...window.__playerHeaderTest!.events])
    expect(midEvents).toEqual([
      'center-mount',
      'actions-v1-mount',
      'actions-v1-cleanup',
      'actions-v2-mount',
    ])

    await currentPage.evaluate(() => window.__playerHeaderTest!.unmountEditor())
    await currentPage.getByTestId('header-center-slot').waitFor({ state: 'detached' })

    const finalEvents = await currentPage.evaluate(() => [...window.__playerHeaderTest!.events])
    expect(finalEvents).toContain('center-cleanup')
    expect(finalEvents).toContain('actions-v2-cleanup')
    expect(diagnostics).toEqual([])
  }, 30000)
})
