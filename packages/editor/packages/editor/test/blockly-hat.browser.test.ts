import { expect, test } from 'bun:test'
import { launchBrowser } from './browser-launcher'

test('a hat dragged directly from the palette snaps on the first drop', async () => {
  const bundle = await Bun.build({
    entrypoints: [import.meta.dir + '/fixtures/blockly-hat.ts'],
    format: 'iife',
    target: 'browser',
  })
  const content = await bundle.outputs[0].text()
  const browser = await launchBrowser()
  try {
    for (const scale of [0.6, 0.86, 1.25]) {
      const page = await browser.newPage()
      await page.setContent(`<body data-scale="${scale}"><div style="height:700px" id="host"></div></body>`)
      await page.addScriptTag({ content })
      const [x, y, endX, endY] = await page.evaluate<number[]>('window.dragPoints()')
      await page.mouse.move(x, y)
      await page.mouse.down()
      await page.mouse.move(endX, endY, { steps: 20 })
      await page.mouse.up()
      expect(await page.evaluate('window.connected()')).toBe(true)
      await page.close()
    }
  } finally {
    await browser.close()
  }
}, 15000)
