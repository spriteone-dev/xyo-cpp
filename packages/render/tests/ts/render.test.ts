import { beforeAll, describe, expect, test } from 'bun:test'
import scratchblocks, {
  fromJSON,
  getStyleCss,
  init,
  loadLanguages,
  newView,
  parse,
  renderSVGString,
} from '../../src/ts/index.ts'
import ja from '../../locales/ja.json'
import ar from '../../locales/ar.json'

beforeAll(async () => {
  loadLanguages({ ja, ar })
  await init()
})

describe('SVG rendering across all 4 styles', () => {
  const sampleScript = `when flag clicked
repeat (10)
  if <touching [edge v]?> then
    turn right (15) degrees // bounce
  else
    move (10) steps
  end
end
stop [all v]`

  test('scratch3 style produces valid SVG with sb3 classes and icons', () => {
    const res = renderSVGString(sampleScript, { style: 'scratch3', scale: 1 })
    expect(res.width).toBeGreaterThan(150)
    expect(res.height).toBeGreaterThan(150)
    expect(res.svg).toContain('<svg ')
    expect(res.svg).toContain('scratchblocks-style-scratch3')
    expect(res.svg).toContain('sb3-events')
    expect(res.svg).toContain('sb3-control')
    expect(res.svg).toContain('sb3-motion')
    expect(res.svg).toContain('sb3-sensing')
    expect(res.svg).toContain('#sb3-greenFlag')
    expect(res.svg).toContain('#sb3-turnRight')
    expect(res.svg).toContain('sb3-comment')
    expect(res.svg).toContain('</svg>')
  })

  test('scratch3-high-contrast style uses high-contrast icons and class', () => {
    const res = renderSVGString(sampleScript, { style: 'scratch3-high-contrast' })
    expect(res.svg).toContain('scratchblocks-style-scratch3-high-contrast')
    expect(res.svg).toContain('#sb3-turnRight-high-contrast')
    expect(res.svg).toContain('#sb3-dropdownArrow-high-contrast')
  })

  test('scratch2 style includes bevel/dark filters and sb-* classes', () => {
    const res = renderSVGString(sampleScript, { style: 'scratch2' })
    expect(res.width).toBeGreaterThan(100)
    expect(res.height).toBeGreaterThan(100)
    expect(res.svg).toContain('scratchblocks-style-scratch2')
    expect(res.svg).toContain('id="bevelFilter"')
    expect(res.svg).toContain('id="inputBevelFilter"')
    expect(res.svg).toContain('id="inputDarkFilter"')
    expect(res.svg).toContain('sb-events sb-bevel')
    expect(res.svg).toContain('#greenFlag')
  })

  test('xyo style renders monochrome geometric outline compatible with Astro design', () => {
    const res = renderSVGString(sampleScript, { style: 'xyo' })
    expect(res.width).toBeGreaterThan(100)
    expect(res.height).toBeGreaterThan(100)
    expect(res.svg).toContain('scratchblocks-style-xyo')
    expect(res.svg).toContain('xyo-sb-outline')
    expect(res.svg).toContain('xyo-sb-field')
    expect(res.svg).toContain('xyo-sb-label')
    expect(res.svg).toContain('xyo-sb-comment-box')
  })

  test('scale option scales SVG width/height', () => {
    const s1 = renderSVGString('move (10) steps', { style: 'scratch3', scale: 1 })
    const s2 = renderSVGString('move (10) steps', { style: 'scratch3', scale: 0.675 })
    expect(s1.width).toBeCloseTo(s2.width, 5)
    expect(s2.svg).toContain(`transform: scale(0.675)`)
  })

  test('cat blocks, extensions, rings, custom colors, diffs, and RTL render cleanly', () => {
    const complex = `when flag clicked :: cat
pen down
say [hello] :: #123456
+ move (10) steps
- turn left (15) degrees
define my block (x) <flag> :: cat
my block (42) <key [space v] pressed?>`

    for (const style of ['scratch3', 'scratch3-high-contrast', 'scratch2', 'xyo'] as const) {
      const res = renderSVGString(complex, { style })
      expect(res.width).toBeGreaterThan(100)
      expect(res.height).toBeGreaterThan(100)
      expect(res.svg).toContain(style !== 'xyo' ? '#123456' : '<svg')
    }

    const s3 = renderSVGString('pen down\nplay drum (1 v) for (0.25) beats', { style: 'scratch3' })
    expect(s3.svg).toContain('#sb3-penBlock')
    expect(s3.svg).toContain('#sb3-musicBlock')
    expect(s3.svg).toContain('sb3-extension-line')

    // Japanese & Arabic (RTL)
    const jaSvg = renderSVGString('緑の旗が押されたとき\n(10) 歩動かす', {
      style: 'scratch3',
      languages: ['en', 'ja'],
    })
    expect(jaSvg.svg).toContain('sb3-events')
    expect(jaSvg.svg).toContain('sb3-motion')
    expect(jaSvg.svg).toContain('歩動かす')

    const arSvg = renderSVGString('عند نقر @greenFlag\nتحرك (10) خطوة', {
      style: 'scratch3',
      languages: ['en', 'ar'],
    })
    expect(arSvg.svg).toContain('sb3-events')
    expect(arSvg.svg).toContain('sb3-motion')
  })

  test('DocumentView exportSVGString / exportSVG and fromJSON roundtrip', () => {
    const doc = parse('when flag clicked\nmove (10) steps')
    const json = JSON.stringify(doc.toJSON())
    const restored = fromJSON(json)
    expect(restored.stringify()).toBe(doc.stringify())

    const view = newView(restored, { style: 'scratch3', scale: 1 })
    const svgXml = view.exportSVGString()
    expect(svgXml).toContain('<style>')
    expect(svgXml).toContain('sb3-motion')
    expect(view.exportSVG().startsWith('data:image/svg+xml;utf8,')).toBe(true)

    expect(() => newView(restored, { style: 'unknown-style' })).toThrow('Unknown style')
    expect(getStyleCss('scratch3')).toContain('.sb3-label')
    expect(getStyleCss('scratch2')).toContain('.sb-label')
    expect(getStyleCss('xyo')).toContain('.xyo-sb-outline')
    expect(scratchblocks.stringify(restored)).toBe('when flag clicked\nmove (10) steps')
  })
})
