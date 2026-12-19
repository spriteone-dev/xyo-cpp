#!/usr/bin/env node
/**
 * Generates packages/render/locales/*.json strictly from BSD-3-Clause
 * scratch-l10n@4.0.46 and MIT scratchblocks command/alias definitions.
 *
 * Usage:
 *   node scripts/build-locales.mjs <scratchblocks-repo> <scratch-l10n-4.0.46-package-dir>
 */
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

const __dirname = path.dirname(fileURLToPath(import.meta.url))
const pkgRoot = path.resolve(__dirname, '..')
const refDir = process.argv[2]
const l10nDir = process.argv[3]

if (!refDir || !l10nDir) {
  console.error('Usage: node scripts/build-locales.mjs <scratchblocks-repo> <scratch-l10n-4.0.46-dir>')
  process.exit(1)
}

// Verify license is BSD-3-Clause before extracting any translations
const l10nPkg = JSON.parse(fs.readFileSync(path.join(l10nDir, 'package.json'), 'utf8'))
if (l10nPkg.license !== 'BSD-3-Clause') {
  console.error(`Refusing to extract from ${l10nPkg.name}@${l10nPkg.version} with license '${l10nPkg.license}' (expected BSD-3-Clause)`)
  process.exit(1)
}

const commandsMod = await import(pathToFileURL(path.join(refDir, 'syntax/commands.js')).href)
const scratchCommands = commandsMod.default

const aliasesMod = await import(pathToFileURL(path.join(refDir, 'locales-src/extra_aliases.js')).href)
const extraAliases = aliasesMod.default

const l10nIndexMod = await import(pathToFileURL(path.join(l10nDir, 'src/supported-locales.mjs')).href)
const localeNames = l10nIndexMod.default ?? l10nIndexMod

function readJSON(p) {
  return JSON.parse(fs.readFileSync(p, 'utf8'))
}

const english = {
  code: 'en',
  mappings: readJSON(path.join(l10nDir, 'editor/blocks/en.json')),
  extensionMappings: readJSON(path.join(l10nDir, 'editor/extensions/en.json')),
}

const faceParts = [
  'faceSensing.nose',
  'faceSensing.mouth',
  'faceSensing.leftEye',
  'faceSensing.rightEye',
  'faceSensing.betweenEyes',
  'faceSensing.leftEar',
  'faceSensing.rightEar',
  'faceSensing.topOfHead',
]
const soundEffects = ['SOUND_EFFECTS_PITCH', 'SOUND_EFFECTS_PAN']
const microbitWhen = [
  'microbit.gesturesMenu.moved',
  'microbit.gesturesMenu.shaken',
  'microbit.gesturesMenu.jumped',
]
const osis = ['CONTROL_STOP_OTHER']
const palette = [
  'CATEGORY_MOTION',
  'CATEGORY_LOOKS',
  'CATEGORY_SOUND',
  'CATEGORY_EVENTS',
  'CATEGORY_CONTROL',
  'CATEGORY_SENSING',
  'CATEGORY_OPERATORS',
  'CATEGORY_VARIABLES',
  'CATEGORY_MYBLOCKS',
]
const mathFuncs = [
  'OPERATORS_MATHOP_ABS',
  'OPERATORS_MATHOP_FLOOR',
  'OPERATORS_MATHOP_CEILING',
  'OPERATORS_MATHOP_SQRT',
  'OPERATORS_MATHOP_SIN',
  'OPERATORS_MATHOP_COS',
  'OPERATORS_MATHOP_TAN',
  'OPERATORS_MATHOP_ASIN',
  'OPERATORS_MATHOP_ACOS',
  'OPERATORS_MATHOP_ATAN',
  'OPERATORS_MATHOP_LN',
  'OPERATORS_MATHOP_LOG',
  'OPERATORS_MATHOP_EEXP',
  'OPERATORS_MATHOP_10EXP',
]

function fixup(key, value, englishValue) {
  let number = 0
  const variables = {}
  englishValue.replace(/\[[^\]]+\]/g, (m) => {
    variables[m] = `%${++number}`
    return m
  })
  value = value.replace(/\[[^\]]+\]/g, (m) => variables[m] ?? m).trim()
  switch (key) {
    case 'EVENT_WHENFLAGCLICKED':
      return value.replace('%1', '@greenFlag')
    case 'MOTION_TURNLEFT':
      return value.replace('%1', '@turnLeft').replace('%2', '%1')
    case 'MOTION_TURNRIGHT':
      return value.replace('%1', '@turnRight').replace('%2', '%1')
    case 'CONTROL_STOP':
      return `${value} %1`
    default:
      return value
  }
}

function translateKey(raw, key) {
  const result = raw.mappings[key] || raw.extensionMappings[key]
  const englishResult = english.mappings[key] || english.extensionMappings[key]
  if (!englishResult || !result) return undefined
  return fixup(key, result, englishResult)
}

const localesOutDir = path.join(pkgRoot, 'locales')
fs.rmSync(localesOutDir, { recursive: true, force: true })
fs.mkdirSync(localesOutDir, { recursive: true })

const generatedCodes = []

for (const code of Object.keys(localeNames)) {
  if (code === 'en') continue
  const blocksPath = path.join(l10nDir, `editor/blocks/${code}.json`)
  const extPath = path.join(l10nDir, `editor/extensions/${code}.json`)
  if (!fs.existsSync(blocksPath) || !fs.existsSync(extPath)) continue

  const raw = {
    code,
    mappings: readJSON(blocksPath),
    extensionMappings: readJSON(extPath),
  }

  const listFor = (items) => items.map((k) => translateKey(raw, k)).filter(Boolean)
  const dictFor = (items) => {
    const out = {}
    for (const k of items) {
      const res = translateKey(raw, k)
      const enVal = english.mappings[k]
      if (res && enVal) out[enVal] = res
    }
    return out
  }

  const procDef = translateKey(raw, 'PROCEDURES_DEFINITION')
  if (!procDef) continue
  const procMatch = /(.*)%1(.*)/.exec(procDef)
  if (!procMatch) continue

  const locale = {
    commands: {},
    dropdowns: {},
    ignorelt: [],
    faceParts: listFor(faceParts),
    soundEffects: listFor(soundEffects),
    microbitWhen: listFor(microbitWhen),
    osis: listFor(osis),
    definePrefix: procMatch[1].trim().split(/ /g).filter(Boolean),
    defineSuffix: procMatch[2].trim().split(/ /g).filter(Boolean),
    palette: dictFor(palette),
    math: listFor(mathFuncs),
    aliases: extraAliases[code] || {},
    name: localeNames[code].name,
  }

  for (const command of scratchCommands) {
    if (!command.id || /^sb2:/.test(command.id) || /^scratchblocks:/.test(command.id)) continue
    const res = translateKey(raw, command.id)
    if (res) locale.commands[command.id] = res
  }

  const commandCount = Object.keys(locale.commands).length
  if (commandCount === 0) continue

  const frac = commandCount / scratchCommands.length
  locale.percentTranslated = Math.max(100, Math.round((frac / 0.94) * 100))

  fs.writeFileSync(
    path.join(localesOutDir, `${code}.json`),
    JSON.stringify(locale, null, 2) + '\n',
    'utf8',
  )
  generatedCodes.push(code)
}

generatedCodes.sort()
fs.writeFileSync(
  path.join(localesOutDir, 'index.json'),
  JSON.stringify(generatedCodes, null, 2) + '\n',
  'utf8',
)

console.log(
  `Generated ${generatedCodes.length} BSD-3-Clause locales from ${l10nPkg.name}@${l10nPkg.version}`,
)
