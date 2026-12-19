/**
 * Complete port of upstream scratchblocks tests/syntax.test.js
 * executed against the C++/WASM @xyo/render engine.
 */
import { beforeAll, describe, expect, test } from 'bun:test'
import {
  allLanguages,
  Block,
  init,
  loadLanguages,
  parse,
  Script,
  type ParseOptions,
} from '../../src/ts/index.ts'

import de from '../../locales/de.json'
import ja from '../../locales/ja.json'
import ko from '../../locales/ko.json'
import pt_br from '../../locales/pt-br.json'
import rap from '../../locales/rap.json'
import uz from '../../locales/uz.json'

beforeAll(async () => {
  loadLanguages({
    de,
    ja,
    ko,
    pt_br,
    rap,
    uz,
  })
  await init()
})

const optionsFor = (code: string): ParseOptions => ({
  languages: ['en', code],
})

function getScript(doc: ReturnType<typeof parse>): Script {
  expect(doc.scripts.length).toBe(1)
  return doc.scripts[0]!
}

function parseScript(code: string, options?: ParseOptions): Script {
  return getScript(parse(code, options))
}

function parseBlock(code: string, options?: ParseOptions): Block {
  const script = getScript(parse(code, options))
  expect(script.blocks.length).toBe(1)
  return script.blocks[0] as Block
}

describe('blocks with symbols', () => {
  const flag = {
    shape: 'hat',
    category: 'events',
    selector: 'whenGreenFlag',
  }

  test('when flag clicked', () => {
    expect(parseBlock('when @greenFlag clicked').info).toMatchObject(flag)
    expect(parseBlock('when green flag clicked').info).toMatchObject(flag)
    expect(parseBlock('when flag clicked').info).toMatchObject(flag)
    expect(parseBlock('when gf clicked').info).toMatchObject(flag)
  })

  test('when flag clicked: de', () => {
    expect(parseBlock('Wenn die grüne Flagge angeklickt', optionsFor('de')).info).toMatchObject(
      flag,
    )
    expect(parseBlock('Wenn ⚑ angeklickt wird', optionsFor('de')).info).toMatchObject(flag)
    expect(parseBlock('Wenn @greenFlag angeklickt wird', optionsFor('de')).info).toMatchObject(flag)
  })

  test('when flag clicked: ja', () => {
    expect(parseBlock('⚑ が押されたとき', optionsFor('ja')).info).toMatchObject(flag)
  })

  const turnLeft = {
    selector: 'turnLeft:',
    shape: 'stack',
    category: 'motion',
  }

  test('turn left', () => {
    expect(parseBlock('turn ccw (15) degrees').info).toMatchObject(turnLeft)
    expect(parseBlock('turn left (15) degrees').info).toMatchObject(turnLeft)
    expect(parseBlock('turn @turnLeft (15) degrees').info).toMatchObject(turnLeft)
  })

  test('turn left: de', () => {
    expect(parseBlock('drehe dich nach links um (15) Grad', optionsFor('de')).info).toMatchObject(
      turnLeft,
    )
    expect(parseBlock('drehe dich ↺ um (15) Grad', optionsFor('de')).info).toMatchObject(turnLeft)
    expect(parseBlock('drehe dich @turnLeft um (15) Grad', optionsFor('de')).info).toMatchObject(
      turnLeft,
    )
  })

  const turnRight = {
    selector: 'turnRight:',
    shape: 'stack',
    category: 'motion',
  }

  test('turn right', () => {
    expect(parseBlock('turn cw (15) degrees').info).toMatchObject(turnRight)
    expect(parseBlock('turn right (15) degrees').info).toMatchObject(turnRight)
    expect(parseBlock('turn @turnRight (15) degrees').info).toMatchObject(turnRight)
  })

  test('turn right: de', () => {
    expect(parseBlock('drehe dich nach rechts um (15) Grad', optionsFor('de')).info).toMatchObject(
      turnRight,
    )
    expect(parseBlock('drehe dich ↻ um (15) Grad', optionsFor('de')).info).toMatchObject(turnRight)
    expect(parseBlock('drehe dich @turnRight um (15) Grad', optionsFor('de')).info).toMatchObject(
      turnRight,
    )
  })
})

describe('literals', () => {
  test('can be parsed', () => {
    const b = parseBlock('say [Hello!] for (2) secs')
    expect((b.children[1] as any).isInput).toBe(true)
    expect((b.children[3] as any).isInput).toBe(true)
  })

  test('variables are not numbers', () => {
    const b = parseBlock('say [Hello!] for (foo) secs')
    expect((b.children[3] as Block).info).toMatchObject({
      category: 'variables',
    })
  })

  test('strings can be backslash-escaped', () => {
    const b = parseBlock('say [hello \\] world]')
    expect((b.children[1] as any).isInput).toBe(true)
    expect((b.children[1] as any).value).toBe('hello ] world')
  })

  test('labels can contain backslashes', () => {
    const code = 'foo \\]'
    expect(parseBlock(code).stringify()).toBe(code)
  })
})

describe('escaping and stringifying', () => {
  test('closing bracket', () => {
    const code = String.raw`say [\]]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('backslash', () => {
    const code = String.raw`say [\\]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('dropdown v should be escaped', () => {
    const code = String.raw`say [ \v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('non-dropdown v should not be escaped', () => {
    const code = String.raw`say [v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('backslash and v', () => {
    const code = String.raw`say [ \\v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('multiple escapes', () => {
    const code = String.raw`say [\\\] \v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('unnecessary escapes should be removed', () => {
    const input = String.raw`say [\[\)\v]`
    const expected = String.raw`say [[)v]`
    expect(parseBlock(input).stringify()).toBe(expected)
  })

  test('#517: hex color (round)', () => {
    const code = String.raw`say (\#000)`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#517: hex color (bracket)', () => {
    const code = String.raw`say [\#000]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#576: colon escaping', () => {
    const code = String.raw`test :\: test`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#576: colon escaping 2', () => {
    const code = String.raw`test :\:\: test`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#576: backslash should not be escaped outside string input', () => {
    const code = String.raw`test \\ test`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('parentheses in number-dropdown', () => {
    const code = String.raw`say (\(\) v)`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('brackets in number-dropdown', () => {
    const code = String.raw`say (\[] v)`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('boolean in number-dropdown', () => {
    const code = String.raw`say (\<> v)`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('parentheses in dropdown', () => {
    const code = String.raw`say [() v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('brackets in dropdown', () => {
    const code = String.raw`say [[\] v]`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#602: diff escaping (+)', () => {
    const code = String.raw`\+ test`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#602: diff escaping (-)', () => {
    const code = String.raw`\- test`
    expect(parseBlock(code).stringify()).toBe(code)
  })

  test('#602: do not escape diffs in the middle', () => {
    const code = String.raw`a + b - c`
    expect(parseBlock(code).stringify()).toBe(code)
  })
})

describe('overrides', () => {
  test('#570: stringifying with shape override', () => {
    const code = 'forever :: stack'
    expect(parseBlock(code).stringify()).toEqual(code)
  })
})

describe('color literals', () => {
  test('work', () => {
    const b = parseBlock('<touching color [#f0f] ?>')
    expect((b.children[2] as any).shape).toBe('color')
    expect((b.children[2] as any).value).toBe('#f0f')
  })

  test('can be round', () => {
    const b = parseBlock('<touching color (#f0f) ?>')
    expect((b.children[2] as any).shape).toBe('color')
    expect((b.children[2] as any).value).toBe('#f0f')
  })
})

describe('recognise lists', () => {
  const variable = {
    category: 'variables',
    selector: 'readVariable',
  }

  test('not a list', () => {
    const b = parseBlock('say (list)')
    expect((b.children[1] as Block).info).toMatchObject(variable)
  })

  const list = {
    category: 'list',
    selector: 'contentsOfList:',
  }

  test('from add command', () => {
    const s = parseScript('say (list)\nadd [x] to [list v]')
    const b = s.blocks[0] as Block
    expect((b.children[1] as Block).info).toMatchObject(list)
  })

  test('from insert command', () => {
    const s = parseScript('say (list)\ninsert [x] at (99 v) of [list v]')
    const b = s.blocks[0] as Block
    expect((b.children[1] as Block).info).toMatchObject(list)
  })

  test('from show command', () => {
    const s = parseScript('say (list)\nshow list [list v]')
    const b = s.blocks[0] as Block
    expect((b.children[1] as Block).info).toMatchObject(list)
  })
})

describe('disambiguation', () => {
  const stringLength = { category: 'operators', selector: 'stringLength:' }
  test('green: length of string', () => {
    expect(parseBlock('(length of [world])').info).toMatchObject(stringLength)
    expect(parseBlock('(length of (foo))').info).toMatchObject(stringLength)
  })

  const lineCount = { category: 'list', selector: 'lineCountOfList:' }
  test('orange: length of list', () => {
    expect(parseBlock('(length of [list v])').info).toMatchObject(lineCount)
  })

  const mathFunc = { category: 'operators', selector: 'computeFunction:of:' }
  test('green: math op', () => {
    expect(parseBlock('([sqrt v] of (9))').info).toMatchObject(mathFunc)
    expect(parseBlock('([sqrt v] of (foo))').info).toMatchObject(mathFunc)
    expect(parseBlock('([e ^ v] of (20))').info).toMatchObject(mathFunc)
  })

  const attributeOf = { category: 'sensing', selector: 'getAttribute:of:' }
  test('blue: attribute of', () => {
    expect(parseBlock('([x position v] of [Sprite1 v])').info).toMatchObject(attributeOf)
    expect(parseBlock('([x position v] of (foo))').info).toMatchObject(attributeOf)
    expect(parseBlock('([e^ v] of (9)').info).toMatchObject(attributeOf)
  })

  const setGraphicEffect = { category: 'looks', id: 'LOOKS_SETEFFECTTO' }
  const changeGraphicEffect = { category: 'looks', id: 'LOOKS_CHANGEEFFECTBY' }
  test('looks: graphic effects', () => {
    expect(parseBlock('set [ghost v] effect to (100)').info).toMatchObject(setGraphicEffect)
    expect(parseBlock('change [ghost v] effect by (5)').info).toMatchObject(changeGraphicEffect)
  })
  test('looks: graphic effects: de', () => {
    expect(parseBlock('setze Effekt [Farbe v] auf (100)', optionsFor('de')).info).toMatchObject(
      setGraphicEffect,
    )
  })

  const setSoundEffect = { category: 'sound', id: 'SOUND_SETEFFECTO' }
  const changeSoundEffect = { category: 'sound', id: 'SOUND_CHANGEEFFECTBY' }
  test('sound: sound effects', () => {
    expect(parseBlock('set [pitch v] effect to (100)').info).toMatchObject(setSoundEffect)
    expect(parseBlock('set [pan left/right v] effect to (100)').info).toMatchObject(setSoundEffect)
    expect(parseBlock('change [pitch v] effect by (5)').info).toMatchObject(changeSoundEffect)
  })
  test('sound: sound effects: de', () => {
    expect(parseBlock('setze Effekt [Höhe v] auf (100)', optionsFor('de')).info).toMatchObject(
      setSoundEffect,
    )
    expect(parseBlock('setze Effekt [Hohe v] auf (100)', optionsFor('de')).info).toMatchObject(
      setSoundEffect,
    )
  })

  test('list contains vs string contains', () => {
    expect(parseBlock('<[list v] contains [f] ?>').info).toMatchObject({
      category: 'list',
      selector: 'list:contains:',
    })
    expect(parseBlock('<[foo] contains [f] ?>').info).toMatchObject({
      category: 'operators',
      id: 'OPERATORS_CONTAINS',
    })
    expect(parseBlock('<(foo) contains [f] ?>').info).toMatchObject({
      category: 'operators',
      id: 'OPERATORS_CONTAINS',
    })
  })

  const stopCap = { shape: 'cap', selector: 'stopScripts', category: 'control' }
  test('stop block cap', () => {
    expect(parseBlock('stop [all v]').info).toMatchObject(stopCap)
    expect(parseBlock('stoppe [alles v]', optionsFor('de')).info).toMatchObject(stopCap)
    expect(parseBlock('[すべてを止める v]', optionsFor('ja')).info).toMatchObject(stopCap)
  })

  const stopStack = { shape: 'stack', selector: 'stopScripts' }
  test('stop block stack', () => {
    expect(parseBlock('stop [other scripts in sprite v]').info).toMatchObject(stopStack)
    expect(parseBlock('stoppe [andere Skripte der Figur v]', optionsFor('de')).info).toMatchObject(
      stopStack,
    )
    expect(
      parseBlock('[スプライトの他のスクリプトを止める v]', optionsFor('ja')).info,
    ).toMatchObject(stopStack)
  })

  test('looks say & microbit when', () => {
    expect(parseBlock('say [hello]').info).toMatchObject({ shape: 'stack', id: 'LOOKS_SAY' })
    expect(parseBlock('sage [Hallo]', optionsFor('de')).info).toMatchObject({
      shape: 'stack',
      id: 'LOOKS_SAY',
    })
    expect(parseBlock('[Hello] と言う', optionsFor('ja')).info).toMatchObject({
      shape: 'stack',
      id: 'LOOKS_SAY',
    })
    expect(parseBlock('when [moved v]').info).toMatchObject({
      shape: 'hat',
      id: 'microbit.whenGesture',
    })
    expect(parseBlock('Wenn [bewegt v]', optionsFor('de')).info).toMatchObject({
      shape: 'hat',
      id: 'microbit.whenGesture',
    })
    expect(parseBlock('[動いた v]とき', optionsFor('ja')).info).toMatchObject({
      shape: 'hat',
      id: 'microbit.whenGesture',
    })
  })

  const simpleRemapping: Array<[Record<string, string>, Record<string, string>]> = [
    [
      {
        en: 'when tilted [any v]',
        de: 'Wenn [biliebig v] geneigt',
        ja: '[どれかの向き v]に傾いたとき',
      },
      { shape: 'hat', id: 'microbit.whenTilted' },
    ],
    [
      { en: 'tilted [any v]?', de: '[biliebig v] geneigt?', ja: '[どれかの向き v]に傾いた' },
      { shape: 'boolean', id: 'microbit.isTilted' },
    ],
    [
      {
        en: 'tilt angle [front v]',
        de: 'Neigungswinkel [nach vorne v]',
        ja: '[前 v]方向の傾き',
      },
      { shape: 'reporter', id: 'microbit.tiltAngle' },
    ],
    [
      {
        en: 'when [any v] key pressed',
        de: 'Wenn Taste [biliebiges v] gedrückt wird',
        ja: '[どれかの v]キーが押されたとき',
      },
      { shape: 'hat', id: 'EVENT_WHENKEYPRESSED' },
    ],
    [
      { en: 'motor [A v] position', de: 'Position von Motor [A v]', ja: 'モーター[A v]の位置' },
      { shape: 'reporter', id: 'ev3.getMotorPosition' },
    ],
    [
      { en: 'distance', de: 'Abstand', ja: '距離' },
      { shape: 'reporter', id: 'ev3.getDistance' },
    ],
    [
      {
        en: 'set light color to (0)',
        de: 'setze Lichtfarbe auf (0)',
        ja: 'ライトの色を (0) にする',
      },
      { shape: 'stack', id: 'wedo2.setLightHue' },
    ],
    [
      { en: 'button [1 v] pressed?', de: 'Knopf [1 v] gedrückt?', ja: 'ボタン [1 v]が押された' },
      { shape: 'boolean', id: 'ev3.buttonPressed' },
    ],
    [
      { en: '[A v] button pressed?', de: 'Knopf [A v] gedrückt?', ja: 'ボタン [A v]が押された' },
      { shape: 'boolean', id: 'microbit.isButtonPressed' },
    ],
    [
      // faceSensing translations were added after scratch-l10n@4.0.46 (BSD-3-Clause)
      { en: 'go to [nose v]' },
      { shape: 'stack', id: 'faceSensing.goToPart' },
    ],
    [
      {
        en: 'go to [mouse-pointer v]',
        de: 'gehe zu [Mauszeiger v]',
        ja: '[マウスのポインタ― v] へ行く',
      },
      { shape: 'stack', id: 'MOTION_GOTO' },
    ],
    [
      { en: 'go to [Sprite v]', de: 'gehe zu [Figur v]', ja: '[スプライト v] へ行く' },
      { shape: 'stack', id: 'MOTION_GOTO' },
    ],
  ]

  for (const [messages, result] of simpleRemapping) {
    test(`remapping ${result.id}: ${messages.en}`, () => {
      expect(parseBlock(messages.en!).info).toMatchObject(result)
      if (messages.de) {
        expect(parseBlock(messages.de, optionsFor('de')).info).toMatchObject(result)
      }
      if (messages.ja) {
        expect(parseBlock(messages.ja, optionsFor('ja')).info).toMatchObject(result)
      }
    })
  }
})

describe('standalone blocks', () => {
  test('reporters may stand alone', () => {
    expect(parseBlock('(variable)').info.shape).toBe('reporter')
    expect(parseBlock('<loud?>').info.shape).toBe('boolean')
  })

  test('standalone inputs get put in stack block', () => {
    expect(parseBlock('[cheesecake]').info.shape).toBe('stack')
    expect(parseBlock('(3.12)').info.shape).toBe('stack')
    expect(parseBlock('(menu v)').info.shape).toBe('stack')
    expect(parseBlock('[dropdown v]').info.shape).toBe('stack')
  })

  test('stack blocks always stand alone', () => {
    expect(parseBlock('stamp').info.shape).toBe('stack')
    expect(parseBlock('say [hi]').info.shape).toBe('stack')
    expect(parseBlock('[thing] (123) (variable)').info.shape).toBe('stack')
  })
})

describe('c blocks', () => {
  const ifBlock = { selector: 'doIf' }

  test('if else', () => {
    expect(parseBlock('if <> then \n  \nend').info).toMatchObject(ifBlock)
    expect(parseBlock('if <> then \n  \nelse\nend').info).toMatchObject(ifBlock)
  })

  test('standalone else/end', () => {
    expect(parseBlock('else').info.shape).toBe('stack')
    expect(parseBlock('end').info.shape).toBe('stack')
  })

  test('#567: comments', () => {
    const script = 'if <> then // comment\nend'
    expect(parseScript(script).stringify()).toEqual(script)
  })

  test('#567: comments cannot be attached to end', () => {
    const script = 'if <> then\nend // comment'
    expect(parseScript(script).stringify()).toEqual('if <> then\nend')
  })

  test('#567/#582: comments cannot be attached to else & no indent for empty if-else', () => {
    const script = 'if <> then\nelse //comment\nend'
    expect(parseScript(script).stringify()).toEqual('if <> then\nelse\nend')
  })

  test('#582: indenting', () => {
    expect(parseScript('if <> then\nstamp\nend').stringify()).toEqual('if <> then\n  stamp\nend')
    expect(parseScript('repeat until <>\nstamp\nend').stringify()).toEqual(
      'repeat until <>\n  stamp\nend',
    )
    expect(parseScript('if <> then\nstamp\nelse\nclear\nend').stringify()).toEqual(
      'if <> then\n  stamp\nelse\n  clear\nend',
    )
  })
})

describe('comparison ops: < and >', () => {
  test('un-escaped comparison operators', () => {
    expect(parseBlock('<[10]<(foo)>').info.selector).toBe('<')
    expect(parseBlock('<[10]<[11]>').info.selector).toBe('<')
    expect(parseBlock('<(foo)<(foo)>').info.selector).toBe('<')
    expect(parseBlock('<(foo)<[11]>').info.selector).toBe('<')
    expect(parseBlock('<[10]>(foo)>').info.selector).toBe('>')
    expect(parseBlock('<[10]>[11]>').info.selector).toBe('>')
    expect(parseBlock('<(foo)>(foo)>').info.selector).toBe('>')
    expect(parseBlock('<(foo)>[11]>').info.selector).toBe('>')
    expect(parseBlock('<<><<>>').info.selector).toBe('<')
    expect(parseBlock('<<>><>>').info.selector).toBe('>')
  })

  test('regression for #399', () => {
    expect(parseBlock('join (1) <(1)=(1)>').children.length).toBe(3)
    expect(parseBlock('go [forward v] <(1) = (1)> layers').children.length).toBe(4)
  })
})

describe('renamed blocks', () => {
  test('Scratch 2 and Scratch 3 names both match', () => {
    expect(parseBlock('say [Hello!] for (2) secs').info).toMatchObject({
      selector: 'say:duration:elapsed:from:',
    })
    expect(parseBlock('say [Hello!] for (2) seconds').info).toMatchObject({
      selector: 'say:duration:elapsed:from:',
    })
    expect(parseBlock('think [Hmm...] for (2) secs').info).toMatchObject({
      selector: 'think:duration:elapsed:from:',
    })
    expect(parseBlock('think [Hmm...] for (2) seconds').info).toMatchObject({
      selector: 'think:duration:elapsed:from:',
    })
    expect(parseBlock('play sound [moo v]').info).toMatchObject({ selector: 'playSound:' })
    expect(parseBlock('start sound [moo v]').info).toMatchObject({ selector: 'playSound:' })
    expect(parseBlock('clear').info).toMatchObject({ selector: 'clearPenTrails' })
    expect(parseBlock('erase all').info).toMatchObject({ selector: 'clearPenTrails' })
    expect(parseBlock('wait (1) secs').info).toMatchObject({ selector: 'wait:elapsed:from:' })
    expect(parseBlock('wait (1) seconds').info).toMatchObject({ selector: 'wait:elapsed:from:' })
    expect(parseBlock('set tempo to (120) bpm').info).toMatchObject({ selector: 'setTempoTo:' })
    expect(parseBlock('set tempo to (120)').info).toMatchObject({ selector: 'setTempoTo:' })
  })
})

describe('translate', () => {
  test('reorders arguments: en -> de -> en', () => {
    const b = parseBlock('go [back v] (1) layers')
    b.translate(allLanguages.de!)
    expect(b.stringify()).toEqual('gehe (1) Ebenen [back v]')
    b.translate(allLanguages.en!)
    expect(b.stringify()).toEqual('go [back v] (1) layers')
  })

  test('turn right: en -> de -> en', () => {
    const b = parseBlock('turn cw (45) degrees')
    b.translate(allLanguages.de!)
    expect(b.stringify()).toEqual('drehe dich nach rechts um (45) Grad')
    b.translate(allLanguages.en!)
    expect(b.stringify()).toEqual('turn cw (45) degrees')
  })

  test('c blocks', () => {
    const b = parseBlock('forever\nmove (10) steps\nend')
    b.translate(allLanguages.de!)
    expect(b.stringify()).toEqual('wiederhole fortlaufend\n  gehe (10) er Schritt\nEnde')
  })

  test('if else: en -> de', () => {
    const b = parseBlock('if <> then\n  stamp\nelse\n  clear\nend')
    b.translate(allLanguages.de!)
    expect(b.stringify()).toEqual(
      'falls <> , dann\n  hinterlasse Abdruck\nsonst\n  lösche alles\nEnde',
    )
  })

  test('when flag clicked: en -> de & ja', () => {
    const b1 = parseBlock('when flag clicked')
    b1.translate(allLanguages.de!)
    expect(b1.stringify()).toEqual('Wenn die grüne Flagge angeklickt')

    const b2 = parseBlock('when flag clicked')
    b2.translate(allLanguages.ja!)
    expect(b2.stringify()).toEqual('緑の旗が押されたとき')
  })

  test('escapes brackets in labels: en -> ko', () => {
    const b = parseBlock('if <mouse down?> then')
    b.translate(allLanguages.ko!)
    expect(b.stringify()).toEqual('만약 <마우스를 클릭했는가?> \\(이\\)라면\nend')
  })

  test('translates stop block: en -> ja', () => {
    const b = parseBlock('stop [all v]')
    b.translate(allLanguages.ja!)
    expect(b.stringify()).toEqual('[all v]')
  })

  test('#549: comments are translated no-op', () => {
    const c = '// hello'
    const s = parseScript(c)
    s.translate(allLanguages.ja!)
    expect(s.stringify()).toEqual(c)
  })

  test('custom blocks (#552, #566)', () => {
    const doc = parse('Definiere (答え) と言う\nsage (答え)\n\n(answer) と言う\n', optionsFor('de'))
    doc.scripts.forEach((s) => s.translate(allLanguages.ja!))
    expect(doc.scripts[0]!.stringify()).toEqual(
      '定義 (答え :: custom-arg) と言う\n(答え :: custom-arg) と言う',
    )
    expect(doc.scripts[1]!.stringify()).toEqual('(答え) と言う :: custom')
  })

  test('#550: translation of end', () => {
    const s = parseScript('forever\nend')
    s.translate(allLanguages.de!)
    expect(s.stringify()).toEqual('wiederhole fortlaufend\nEnde')
  })
})

describe('define hats', () => {
  const defineHat = {
    shape: 'define-hat',
    category: 'custom',
    selector: 'procDef',
  }

  test('empty & en & de', () => {
    expect(parseBlock('define').info).toMatchObject(defineHat)
    expect(parseBlock('define foo (bar) quxx').info).toMatchObject(defineHat)
    expect(parseBlock('Definiere foo (bar) quxx', optionsFor('de')).info).toMatchObject(defineHat)
  })

  test('translate en -> de & #551', () => {
    const b1 = parseBlock('define foo (bar) quxx')
    b1.translate(allLanguages.de!)
    expect(b1.stringify()).toEqual('Definiere foo (bar :: custom-arg) quxx')

    const b2 = parseBlock('define foo (bar :: custom-arg) quxx')
    b2.translate(allLanguages.de!)
    expect(b2.stringify()).toEqual('Definiere foo (bar :: custom-arg) quxx')
  })

  test('matches define keyword last (pt_br)', () => {
    expect(
      parseBlock('defina o estilo de rotação para [left-right v]', optionsFor('pt_br')).info,
    ).toMatchObject({ category: 'motion', selector: 'setRotationStyle' })
    expect(parseBlock('defina o tamanho como (100) %', optionsFor('pt_br')).info).toMatchObject({
      category: 'looks',
      selector: 'setSizeTo:',
    })
    expect(parseBlock('defina foo (bar) quxx', optionsFor('pt_br')).info).toMatchObject(defineHat)
  })

  test('rap three-word prefix & uz two-word suffix', () => {
    expect(parseBlock('haka tano te foo (bar) quxx', optionsFor('rap')).info).toMatchObject(
      defineHat,
    )
    expect(parseBlock('foo (bar) quxx ni belgilash', optionsFor('uz')).info).toMatchObject(
      defineHat,
    )
  })

  test('cat define blocks get properly stringified', () => {
    const code = 'define test :: cat'
    expect(parseBlock(code).stringify()).toBe(code)
  })
})

describe('misc regression test', () => {
  test('#534', () => {
    expect(parseBlock('::+').info).toMatchObject({ category: 'obsolete' })
  })
})

describe('diff', () => {
  test('#588: diff is at the beginning, first-level diff', () => {
    const code = '- show\n  forever\n+   show\n    hide\n  end'
    expect(parseScript(code).stringify()).toEqual(code)
  })

  test('#588: diff is at the beginning, no first-level diff', () => {
    const code = '  show\n  forever\n+   show\n    hide\n  end'
    expect(parseScript(code).stringify()).toEqual(code)
  })

  test('#602: stringify does not duplicate diff', () => {
    const code = '+ forever\n+   show\n+ end'
    expect(parseScript(code).stringify()).toEqual(code)
  })

  test('#602: negation diff gets stringified', () => {
    const code = '- clear'
    expect(parseScript(code).stringify()).toEqual(code)
  })

  test('#602: negation override gets stringified', () => {
    const code = 'clear :: -\nsay (answer :: -)'
    expect(parseScript(code).stringify()).toEqual(code)
  })
})
