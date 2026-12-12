import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4337'
const CHROME_PATH = '/etc/profiles/per-user/nakasyou/bin/google-chrome'

let server: ChildProcess | undefined
async function main() {
  server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4337', '--strictPort'], { cwd: root, stdio: 'pipe' })
  for (let i = 0; i < 100; i++) {
    try {
      if ((await fetch(base)).ok) break
    } catch {}
    await new Promise((r) => setTimeout(r, 100))
  }
  const browser: Browser = await launchBrowser({ executablePath: CHROME_PATH, args: ['--no-sandbox', '--disable-dev-shm-usage'] })
  const page: Page = await browser.newPage({ viewport: { width: 1280, height: 800 } })
  page.on('pageerror', (err) => console.log('[pageerror]', String(err).slice(0, 400)))
  await page.goto(base, { waitUntil: 'networkidle' })
  await page.getByTestId('main-tab-costumes').click()
  const surface = page.getByTestId('costume-paint-surface')
  await surface.waitFor({ state: 'visible' })
  if (await page.getByTestId('bitmap-editor-canvas').isVisible()) {
    await page.getByRole('button', { name: 'ベクターに変換' }).click()
  }
  await page.getByTestId('vector-shape-select').last().click()
  await page.keyboard.press('Control+A')
  await page.waitForTimeout(800)
  await page.keyboard.press('Delete')
  await page.waitForTimeout(800)
  const box = await surface.boundingBox()
  const cx = box!.x + box!.width / 2
  const cy = box!.y + box!.height / 2
  await page.getByTestId('vector-shape-rect').last().click()
  await page.mouse.move(cx - 110, cy - 60)
  await page.mouse.down()
  await page.mouse.move(cx + 110, cy + 60, { steps: 12 })
  await page.mouse.up()
  await page.getByTestId('vector-shape-reshape').last().click()
  await page.waitForSelector('[data-vector-path-point]')
  await page.waitForTimeout(800)
  async function centers() {
    const all = page.locator('[data-vector-path-point]')
    const n = await all.count()
    const out: Array<{ x: number; y: number; pressed: boolean; idx: number }> = []
    for (let i = 0; i < n; i++) {
      const b = await all.nth(i).boundingBox()
      if (!b) continue
      out.push({ x: b.x + b.width / 2, y: b.y + b.height / 2, pressed: (await all.nth(i).getAttribute('aria-pressed')) === 'true', idx: Number(await all.nth(i).getAttribute('data-point-index')) })
    }
    return out
  }
  const undoBtn = page.locator('button[aria-label="Undo"]:visible')
  console.log('undo disabled before:', await undoBtn.isDisabled())
  const c0 = await centers()
  console.log('before:', JSON.stringify(c0.map((c) => ({ x: Math.round(c.x), y: Math.round(c.y), idx: c.idx }))))
  // Select two anchors via clicks (deterministic), like the real test.
  const handles = page.locator('[data-vector-path-point]')
  await handles.first().click()
  await page.keyboard.down('Shift')
  await handles.nth(1).click()
  await page.keyboard.up('Shift')
  await page.waitForTimeout(800)
  const cSel = await centers()
  console.log('selected:', JSON.stringify(cSel.filter((c) => c.pressed).map((c) => c.idx)))
  const target = cSel.filter((c) => c.pressed).sort((a, b) => a.x - b.x)[0]!
  await page.mouse.move(target.x, target.y)
  await page.mouse.down()
  await page.mouse.move(target.x + 60, target.y, { steps: 10 })
  await page.waitForTimeout(500)
  await page.mouse.up()
  await page.waitForTimeout(800)
  const c1 = await centers()
  console.log('after:', JSON.stringify(c1.map((c) => ({ x: Math.round(c.x), y: Math.round(c.y), pressed: c.pressed, idx: c.idx }))))
  console.log('undo disabled after:', await undoBtn.isDisabled())
  await browser.close()
  server?.kill()
}
main().catch((e) => { console.error(e); server?.kill(); process.exit(1) })
