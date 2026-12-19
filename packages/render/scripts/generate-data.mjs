#!/usr/bin/env node
/**
 * Generates C++ headers (generated_commands.hpp, generated_assets.hpp) and
 * copies locale JSON files from the scratchblocks reference repository.
 *
 * Usage:
 *   node scripts/generate-data.mjs <path-to-scratchblocks-repo>
 */
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

const __dirname = path.dirname(fileURLToPath(import.meta.url))
const pkgRoot = path.resolve(__dirname, '..')
const refDir = process.argv[2]

if (!refDir) {
  console.error('Usage: node scripts/generate-data.mjs <path-to-scratchblocks-repo>')
  process.exit(1)
}

function escapeCppStr(s) {
  let out = '"'
  for (let i = 0; i < s.length; i++) {
    const ch = s[i]
    const code = s.charCodeAt(i)
    if (ch === '\\') out += '\\\\'
    else if (ch === '"') out += '\\"'
    else if (ch === '\n') out += '\\n'
    else if (ch === '\r') out += '\\r'
    else if (ch === '\t') out += '\\t'
    else if (code < 0x20) out += `\\x${code.toString(16).padStart(2, '0')}`
    else out += ch
  }
  out += '"'
  return out
}

function rawCppStr(s) {
  const delim = 'XYO_RAW_ASSET'
  if (s.includes(`)${delim}"`)) {
    throw new Error('Delimiter collision in raw string literal')
  }
  return `R"${delim}(${s})${delim}"`
}

// Lightweight mock DOM to serialize SVG elements from scratch2/style.js and scratch3/style.js verbatim
class MockNode {
  constructor(tag, isCdata = false, text = '') {
    this.tag = tag
    this.isCdata = isCdata
    this.text = text
    this.attrs = new Map()
    this.children = []
    this.textContent = ''
  }
  setAttributeNS(_ns, key, val) {
    this.attrs.set(key, String(val))
  }
  appendChild(child) {
    this.children.push(child)
    return child
  }
  serialize() {
    if (this.isCdata) return `<![CDATA[${this.text}]]>`
    let out = `<${this.tag}`
    for (const [k, v] of this.attrs.entries()) {
      const esc = v
        .replace(/&/g, '&amp;')
        .replace(/"/g, '&quot;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;')
      out += ` ${k}="${esc}"`
    }
    if (this.children.length === 0 && !this.textContent) {
      out += '/>'
      return out
    }
    out += '>'
    if (this.textContent) {
      out += this.textContent
        .replace(/&/g, '&amp;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;')
    }
    for (const c of this.children) {
      out += c.serialize()
    }
    out += `</${this.tag}>`
    return out
  }
}

const mockWindow = {
  document: {
    createElementNS(_ns, name) {
      return new MockNode(name)
    },
    createElement(name) {
      return new MockNode(name)
    },
  },
  DOMParser: class {
    parseFromString() {
      return {
        createCDATASection(content) {
          return new MockNode('', true, content)
        },
      }
    }
  },
  XMLSerializer: class {
    serializeToString(node) {
      return node.serialize()
    }
  },
}

// 1. Load commands.js
const commandsMod = await import(pathToFileURL(path.join(refDir, 'syntax/commands.js')).href)
const commands = commandsMod.default

// 2. Load scratch2 & scratch3 styles/icons/filters
const s2DrawMod = await import(pathToFileURL(path.join(refDir, 'scratch2/draw.js')).href)
s2DrawMod.default.init(mockWindow)
const s2StyleMod = await import(pathToFileURL(path.join(refDir, 'scratch2/style.js')).href)
const S2Style = s2StyleMod.default

const s3DrawMod = await import(pathToFileURL(path.join(refDir, 'scratch3/draw.js')).href)
s3DrawMod.default.init(mockWindow)
const s3StyleMod = await import(pathToFileURL(path.join(refDir, 'scratch3/style.js')).href)
const S3Style = s3StyleMod.default

// Generate src/cpp/generated_commands.hpp
const cppDir = path.join(pkgRoot, 'src/cpp')
fs.mkdirSync(cppDir, { recursive: true })

let cmdHpp = `// Auto-generated from scratchblocks/syntax/commands.js — DO NOT EDIT MANUALLY
#pragma once

#include <cstddef>
#include <string_view>

namespace xyo::render {

struct RawCommandDef {
  std::string_view id;
  std::string_view selector;
  std::string_view spec;
  std::string_view shape;
  std::string_view category;
  bool hasLoopArrow;
};

inline constexpr RawCommandDef kScratchCommands[] = {
`

for (const def of commands) {
  const id = def.id || `sb2:${def.selector}`
  const selector = def.selector || `sb3:${id}`
  const spec = def.spec || ''
  const shape = def.shape || 'stack'
  const category = def.category || 'obsolete'
  const hasLoopArrow = def.hasLoopArrow ? 'true' : 'false'
  cmdHpp += `  {${escapeCppStr(id)}, ${escapeCppStr(selector)}, ${escapeCppStr(spec)}, ${escapeCppStr(shape)}, ${escapeCppStr(category)}, ${hasLoopArrow}},\n`
}

cmdHpp += `};

inline constexpr std::size_t kScratchCommandCount = sizeof(kScratchCommands) / sizeof(kScratchCommands[0]);

} // namespace xyo::render
`

fs.writeFileSync(path.join(cppDir, 'generated_commands.hpp'), cmdHpp, 'utf8')
console.log(`Generated generated_commands.hpp (${commands.length} commands)`)

// Generate src/cpp/generated_assets.hpp
// Note: Replace post-AGPL faceSensing extension icons with clean original MIT geometric SVGs.
const cleanFaceIcon = (id, strokeColor, accentColor) =>
  `<g id="${id}"><path d="M9 13V9H13M27 9H31V13M31 27V31H27M13 31H9V27" fill="none" stroke="${strokeColor}" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/><circle cx="16" cy="18" r="2" fill="${accentColor}"/><circle cx="24" cy="18" r="2" fill="${accentColor}"/><path d="M15 24C16.8 26.2 23.2 26.2 25 24" fill="none" stroke="${accentColor}" stroke-width="2.2" stroke-linecap="round"/></g>`

function serializeS3Icons(icons, highContrast) {
  return icons
    .map((el) => {
      const id = el.attrs.get('id')
      if (id === 'sb3-faceSensingBlock') {
        return cleanFaceIcon('sb3-faceSensingBlock', '#ffffff', '#ffffff')
      }
      if (id === 'sb3-faceSensingBlock-high-contrast') {
        return cleanFaceIcon('sb3-faceSensingBlock-high-contrast', '#0b8e69', '#231f20')
      }
      return el.serialize()
    })
    .join('')
}

const s2IconsXml = S2Style.makeIcons().map(el => el.serialize()).join('')
const s2FiltersXml = [
  S2Style.bevelFilter('bevelFilter', false).serialize(),
  S2Style.bevelFilter('inputBevelFilter', true).serialize(),
  S2Style.darkFilter('inputDarkFilter').serialize(),
].join('')
const s2Css = S2Style.cssContent

const s3OriginalIconsXml = serializeS3Icons(S3Style.makeOriginalIcons(), false)
const s3HighContrastIconsXml = serializeS3Icons(S3Style.makeHighContrastIcons(), true)
const s3Css = S3Style.cssContent

const assetsHpp = `// Auto-generated from scratchblocks scratch2/style.js & scratch3/style.js — DO NOT EDIT MANUALLY
#pragma once

#include <string_view>

namespace xyo::render::assets {

inline constexpr std::string_view kScratch2Css = ${rawCppStr(s2Css)};
inline constexpr std::string_view kScratch2FiltersXml = ${rawCppStr(s2FiltersXml)};
inline constexpr std::string_view kScratch2IconsXml = ${rawCppStr(s2IconsXml)};

inline constexpr std::string_view kScratch3Css = ${rawCppStr(s3Css)};
inline constexpr std::string_view kScratch3OriginalIconsXml = ${rawCppStr(s3OriginalIconsXml)};
inline constexpr std::string_view kScratch3HighContrastIconsXml = ${rawCppStr(s3HighContrastIconsXml)};

} // namespace xyo::render::assets
`

fs.writeFileSync(path.join(cppDir, 'generated_assets.hpp'), assetsHpp, 'utf8')
console.log(`Generated generated_assets.hpp (s2=${s2IconsXml.length}B, s3=${s3OriginalIconsXml.length}B, s3hc=${s3HighContrastIconsXml.length}B)`)
console.log('Note: Locales are generated separately via scripts/build-locales.mjs from BSD-3-Clause scratch-l10n@4.0.46.')
