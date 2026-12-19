#!/usr/bin/env bun
// Pack browser WASM artifacts from pnsk-lab/xyo-cpp GitHub Releases (default: web-assets-v1)
// or from a local pnsk-lab/xyo-cpp checkout into packages/editor/public/xyo-cpp (gitignored).
import { copyFile, mkdir, readdir, rm } from 'node:fs/promises'
import { existsSync } from 'node:fs'
import { spawnSync } from 'node:child_process'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

const DEFAULT_RELEASE_URL =
  'https://github.com/pnsk-lab/xyo-cpp/releases/download/web-assets-v1/llvm-assets.tar.gz'

const editorRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..')
const outDir = join(editorRoot, 'public', 'xyo-cpp')
const localArg = process.argv[2] ?? process.env.XYO_CPP_DIR
const releaseUrl = process.env.XYO_CPP_RELEASE_URL ?? DEFAULT_RELEASE_URL

const required = ['xyo_browser_unified.mjs', 'xyo_browser_unified.wasm']
const optional = [
  'xyo_browser_ir.mjs',
  'xyo_browser_ir.wasm',
  'llc-browser.mjs',
  'llc-browser.wasm',
  'lld-browser.mjs',
  'lld-browser.wasm',
]

await mkdir(outDir, { recursive: true })

if (localArg) {
  const assetsDir = join(resolve(localArg), 'web', 'llvm-jit', 'public', 'llvm-assets')
  const missing = required.filter((name) => !existsSync(join(assetsDir, name)))
  if (missing.length > 0) {
    console.error(`xyo-cpp WASM artifacts missing in ${assetsDir}: ${missing.join(', ')}`)
    process.exit(1)
  }
  let copied = 0
  for (const name of [...required, ...optional]) {
    const src = join(assetsDir, name)
    if (!existsSync(src)) continue
    await copyFile(src, join(outDir, name))
    console.log(`copied ${name}`)
    copied++
  }
  console.log(`packed ${copied} files from ${assetsDir} into ${outDir}`)
  process.exit(0)
}

const archivePath = join(outDir, 'llvm-assets.tar.gz')
console.log(`downloading ${releaseUrl}...`)
const res = await fetch(releaseUrl, { redirect: 'follow' })
if (!res.ok) {
  console.error(`failed to download ${releaseUrl}: HTTP ${res.status}`)
  process.exit(1)
}
await Bun.write(archivePath, await res.arrayBuffer())

const extract = spawnSync('tar', ['-xzf', archivePath, '-C', outDir], { stdio: 'inherit' })
await rm(archivePath, { force: true })
if (extract.status !== 0) {
  console.error(`failed to extract archive (exit ${extract.status})`)
  process.exit(1)
}

// Flatten if the archive extracted into a nested directory (e.g. llvm-assets/).
const entries = await readdir(outDir, { withFileTypes: true })
if (entries.length === 1 && entries[0].isDirectory()) {
  const nested = join(outDir, entries[0].name)
  for (const file of await readdir(nested)) {
    await copyFile(join(nested, file), join(outDir, file))
  }
  await rm(nested, { recursive: true, force: true })
}

const files = await readdir(outDir)
const missing = required.filter((name) => !files.includes(name))
if (missing.length > 0) {
  console.error(`downloaded release is missing required files: ${missing.join(', ')} (found: ${files.join(', ')})`)
  process.exit(1)
}
console.log(`packed ${files.length} files from release into ${outDir}: ${files.join(', ')}`)
