import { beforeAll, describe, expect, test } from 'bun:test'
import {
  blockPath as webBlockPath,
  translatePath as webTranslatePath,
  type BlockKind,
} from '../../../../apps/web/src/components/scratchGeometry.ts'
import { blockPath, init, renderSVGString, translatePath } from '../../src/ts/index.ts'
import { getWasmSync } from '../../src/ts/wasm.ts'

beforeAll(async () => {
  await init()
})

describe('Astro scratchGeometry.ts 100% compatibility', () => {
  const kinds: BlockKind[] = ['stack', 'hat', 'cap', 'c', 'reporter', 'boolean', 'field']
  const sizes: Array<[number, number, number?]> = [
    [240, 48],
    [240, 60],
    [100, 30],
    [260, 110, 46],
    [260, 140, 56],
    [320, 185.5, 52.25],
    [40, 24],
    [16, 16],
    [10, 10],
    [79.5, 35],
    [120, 69],
    [120, 70, 46],
    [NaN, NaN],
    [-5, 0],
  ]

  test('C++/WASM blockPath matches apps/web scratchGeometry.ts character-for-character', () => {
    const bridge = getWasmSync()
    for (const kind of kinds) {
      for (const [w, h, head] of sizes) {
        const expected = webBlockPath(kind, w, h, head)
        const actualPublic = blockPath(kind, w, h, head)
        const actualWasm = bridge.astroBlockPath(kind, w, h, head ?? 46)
        expect(actualWasm).toBe(expected)
        expect(actualPublic).toBe(expected)
      }
    }
  })

  test('C++/WASM translatePath matches apps/web scratchGeometry.ts character-for-character', () => {
    const bridge = getWasmSync()
    const samples = [
      webBlockPath('hat', 240, 60),
      webBlockPath('c', 260, 122, 56),
      webBlockPath('stack', 240, 56),
      webBlockPath('cap', 200, 48),
      webBlockPath('reporter', 120, 30),
      webBlockPath('boolean', 140, 32),
      webBlockPath('field', 42, 30),
    ]
    const offsets: Array<[number, number]> = [
      [0, 0],
      [0, 52],
      [18, 100],
      [-12.5, 33.75],
      [100.123, 200.456],
    ]
    for (const path of samples) {
      for (const [dx, dy] of offsets) {
        const expected = webTranslatePath(path, dx, dy)
        const actualPublic = translatePath(path, dx, dy)
        const actualWasm = bridge.astroTranslatePath(path, dx, dy)
        expect(actualWasm).toBe(expected)
        expect(actualPublic).toBe(expected)
      }
    }
  })

  test('xyo monochrome style renders Astro showcase script cleanly', () => {
    const code = `when flag clicked
repeat (10)
  change [counter v] by (1)
end`
    const { svg, width, height } = renderSVGString(code, { style: 'xyo' })
    expect(width).toBeGreaterThan(150)
    expect(height).toBeGreaterThan(100)
    expect(svg).toContain('class="xyo-sb-outline"')
    expect(svg).toContain('counter')
  })
})
