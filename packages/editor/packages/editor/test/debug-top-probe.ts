import { spawn, type ChildProcess } from 'node:child_process'
import { join } from 'node:path'
import type { Browser, Page } from 'playwright-core'
import { launchBrowser } from './browser-launcher'

const root = join(import.meta.dir, '..')
const base = 'http://127.0.0.1:4335'
const CHROME_PATH = '/etc/profiles/per-user/nakasyou/bin/google-chrome'

let server: ChildProcess | undefined
async function main() {
  server = spawn('bun', ['x', 'vite', '--host', '127.0.0.1', '--port', '4335', '--strictPort'], { cwd: root, stdio: 'pipe' })
  for (let i = 0; i < 100; i++) {
    try {
      if ((await fetch(base)).ok) break
    } catch {}
    await new Promise((r) => setTimeout(r, 100))
  }
  const browser: Browser = await launchBrowser({ executablePath: CHROME_PATH, args: ['--no-sandbox', '--disable-dev-shm-usage'] })
  const page: Page = await browser.newPage({ viewport: { width: 1280, height: 800 } })
  page.on('console', (msg) => { const t = msg.text(); if (t.includes('[dbg-')) console.log('[browser]', t.slice(0, 900)) })
  page.on('pageerror', (err) => console.log('[pageerror]', String(err).slice(0, 300)))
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
    const out: Array<{ x: number; y: number; pressed: boolean }> = []
    for (let i = 0; i < n; i++) {
      const b = await all.nth(i).boundingBox()
      if (!b) continue
      out.push({ x: b.x + b.width / 2, y: b.y + b.height / 2, pressed: (await all.nth(i).getAttribute('aria-pressed')) === 'true' })
    }
    return out
  }
  const c0 = await centers()
  console.log('handles:', JSON.stringify(c0.map((c) => ({ x: Math.round(c.x), y: Math.round(c.y) }))))
  const sorted = [...c0].sort((a, b) => a.y - b.y)
  const topRow = sorted.slice(0, 2)
  const bottomRow = sorted.slice(2)
  const midY = (Math.max(...topRow.map((c) => c.y)) + Math.min(...bottomRow.map((c) => c.y))) / 2
  const xs = c0.map((c) => c.x)
  const start = { x: Math.min(...xs) - 60, y: Math.min(...topRow.map((c) => c.y)) - 40 }
  const end = { x: Math.max(...xs) + 60, y: midY }
  console.log('marquee client start/end:', JSON.stringify({ start, end }))
  await page.mouse.move(start.x, start.y)
  await page.mouse.down()
  await page.mouse.move(end.x, end.y, { steps: 12 })
  await page.mouse.up()
  await page.waitForTimeout(1200)
  console.log('selected:', await page.locator('[data-vector-path-point][aria-pressed="true"]').count())
  await browser.close()
  server?.kill()
}
main().catch((e) => { console.error(e); server?.kill(); process.exit(1) })
