// Real generated-app smoke test for `xyo html`.  Serve the exported directory
// and open it in headless Chrome; the project's list output must print 100.
'use strict'
const assert = require('node:assert/strict')
const fs = require('node:fs/promises')
const http = require('node:http')
const path = require('node:path')
const { chromium } = require('../../web/llvm-jit/node_modules/playwright-core')

;(async () => {
  const root = path.resolve(process.argv[2] || '.xyo-native-html/demo')
  const requests = []
  const server = http.createServer(async (req, res) => {
    const relative = new URL(req.url, 'http://localhost').pathname
    requests.push(relative)
    const filename = path.resolve(root, '.' + (relative === '/' ? '/index.html' : relative))
    if (!filename.startsWith(root + path.sep)) {
      res.writeHead(403).end()
      return
    }
    try {
      let data = await fs.readFile(filename)
      // Emscripten caches environ before callMain. Set test flags inside
      // preRun so this also checks that the precompiled path was taken.
      if (relative === '/player.js') {
        data = data.toString().replace('Object.assign(m.ENV, {',
          "Object.assign(m.ENV, { XYO_EXIT_FRAMES: '120', XYO_NATIVE_WASM_VERBOSE: '1',")
      }
      const type =
        {
          '.wasm': 'application/wasm',
          '.js': 'text/javascript',
          '.html': 'text/html',
          '.json': 'application/json',
        }[path.extname(filename)] || 'application/octet-stream'
      res.writeHead(200, { 'Content-Type': type }).end(data)
    } catch {
      res.writeHead(404).end()
    }
  })
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve))
  let browser
  try {
    browser = await chromium.launch({
      executablePath: process.env.CHROME_PATH || '/usr/bin/google-chrome-stable',
      headless: true,
      args: ['--no-sandbox', '--disable-dev-shm-usage'],
    })
    const origin = 'http://127.0.0.1:' + server.address().port
    const page = await browser.newPage()
    const logs = []
    const errors = []
    page.on('console', (msg) => logs.push(msg.text()))
    page.on('pageerror', (error) => errors.push(String(error)))
    await page.addInitScript(() => {
      window.xyoTestLines = []
      const log = console.log
      console.log = (...args) => {
        window.xyoTestLines.push(args.join(' '))
        log(...args)
      }
    })
    await page.goto(origin + '/')
    await page.waitForFunction(
      () =>
        !document.getElementById('start').disabled ||
        document.getElementById('status').textContent.startsWith('起動失敗'),
      null,
      { timeout: 30000 },
    )
    assert.equal(
      await page.locator('#start').isEnabled(),
      true,
      (await page.locator('#status').textContent()) + '\n' + logs.join('\n'),
    )
    assert.equal(await page.evaluate(() => window.xyoAot.report.mode), 'native-wasm')
    assert.ok((await page.evaluate(() => window.xyoAot.report.compiledScripts)) >= 1)
    await page.evaluate(() => {
      const m = window.xyoAot.module
      if (m.ENV.XYO_NATIVE_WASM_PROC !== '0') throw new Error('synchronous procedure JIT enabled')
      const callMain = m.callMain
      m.callMain = (args) => {
        window.xyoTestArgs = args
        window.xyoTestAudio = !!m.xyoAudio
        return callMain([...args, '--print-list', 'output'])
      }
    })
    assert.equal(await page.inputValue('#fps'), '30')
    await page.selectOption('#fps', '60')
    await page.locator('#start').click()
    const args = await page.evaluate(() => window.xyoTestArgs)
    assert.equal(args[args.indexOf('--fps') + 1], '60')
    assert.ok(await page.evaluate(() => window.xyoTestAudio))
    try {
      await page.waitForFunction(() => window.xyoTestLines.includes('100'), null, {
        timeout: 20000,
      })
    } catch (error) {
      console.error('Browser logs:\n' + logs.join('\n'))
      console.error('Page errors:\n' + errors.join('\n'))
      console.error('Status:', await page.locator('#status').textContent())
      throw error
    }
    await page.waitForFunction(() => parseFloat(document.querySelector('#actual-fps')?.textContent) > 0)
    console.log('FPS meter:', await page.locator('#actual-fps').textContent())
    assert.deepEqual(errors, [], errors.join('\n'))
    assert.ok(
      logs.some((line) => line.includes('xyo-native-wasm: loaded')),
      logs.join('\n'),
    )
    assert.ok(!requests.some((url) => /compiler|llvm|lld|\.wasm-lexer/.test(url)), requests.join('\n'))
    console.log('PASS: native-wasm app, precompiled warp loop prints 100, no compiler asset requests')
  } finally {
    if (browser) await browser.close()
    await new Promise((resolve) => server.close(resolve))
  }
})().catch((error) => {
  console.error(error)
  process.exitCode = 1
})
