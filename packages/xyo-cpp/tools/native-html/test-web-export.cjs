'use strict'
const fs = require('node:fs')
const http = require('node:http')
const path = require('node:path')
const { chromium } = require('/home/kicky/dev/cpp/xyo-cpp/packages/xyo-cpp/web/llvm-jit/node_modules/playwright-core')

;(async () => {
  const root = '/home/kicky/dev/cpp/xyo-cpp/packages/xyo-cpp/build-wasm-web'
  const server = http.createServer((req, res) => {
    const rel = new URL(req.url, 'http://x').pathname
    const file = path.resolve(root, '.' + (rel === '/' ? '/xyo.html' : rel))
    try {
      const data = fs.readFileSync(file)
      const type = { '.wasm': 'application/wasm', '.js': 'text/javascript', '.html': 'text/html' }[path.extname(file)] || 'application/octet-stream'
      res.writeHead(200, { 'Content-Type': type }).end(data)
    } catch { res.writeHead(404).end() }
  })
  await new Promise((r) => server.listen(0, '127.0.0.1', r))
  const origin = 'http://127.0.0.1:' + server.address().port
  const browser = await chromium.launch({
    executablePath: '/usr/bin/google-chrome-stable', headless: true,
    args: ['--no-sandbox', '--disable-dev-shm-usage'],
  })
  const page = await browser.newPage()
  const errors = []
  page.on('pageerror', (e) => errors.push(String(e)))
  page.on('console', (m) => { if (m.type() === 'error' && !(m.location() && String(m.location().url).includes('favicon'))) errors.push('console: ' + m.text()) })

  await page.goto(origin + '/xyo.html')
  // load the project through the file input
  await page.setInputFiles('#file', '/home/kicky/dev/cpp/xyo-cpp/packages/xyo-cpp/examples/fx_demo.sb3')
  await page.waitForFunction(() => !document.getElementById('export').disabled, null, { timeout: 30000 })
  console.log('project loaded, export button enabled')

  // click export and capture the download
  const [download] = await Promise.all([
    page.waitForEvent('download', { timeout: 180000 }),
    page.click('#export'),
  ])
  const outPath = '/home/kicky/dev/cpp/xyo-cpp/tmp/exported-app.html'
  await download.saveAs(outPath)
  const size = fs.statSync(outPath).size
  console.log('downloaded:', size, 'bytes')
  const status = await page.locator('#status').textContent()
  console.log('status:', status.slice(0, 120))

  // open the exported file directly via file://
  const page2 = await browser.newPage()
  page2.on('pageerror', (e) => errors.push('exported: ' + String(e)))
  await page2.goto('file://' + outPath)
  try {
    await page2.waitForFunction(
      () => !document.getElementById('start').disabled ||
        document.getElementById('status').textContent.startsWith('起動失敗'),
      null, { timeout: 60000 })
  } catch (e) { errors.push('exported boot timeout: ' + await page2.locator('#status').textContent()) }
  const stat2 = await page2.locator('#status').textContent()
  const enabled = await page2.locator('#start').isEnabled()
  console.log('exported status:', stat2.slice(0, 100))
  console.log('exported start enabled:', enabled)
  if (enabled) {
    await page2.click('#start')
    await page2.waitForTimeout(3000)
    console.log('running:', (await page2.locator('#status').textContent()).slice(0, 60))
  }
  if (errors.length) console.log('errors:', errors.slice(0, 6).join('\n'))
  const pass = enabled && errors.length === 0
  console.log(pass ? 'PASS' : 'FAIL')
  await browser.close()
  server.close()
  process.exit(pass ? 0 : 1)
})().catch((e) => { console.error(e); process.exit(1) })
