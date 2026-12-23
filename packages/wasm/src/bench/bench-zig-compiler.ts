/**
 * bench-zig-compiler.ts — TypeScript `compileSb3` vs Zig `scratch2wasm`.
 *
 * Compares, on identical input bytes (UTF-8 `project.json`):
 *
 *  1. Compile time (median ms) of
 *       - TS:            in-process `compileSb3(bytes)` (`src/index.ts`)
 *       - Zig WASM:      `zig-out/bin/scratch2wasm_compiler.mjs`
 *                        (`createScratch2WasmCompiler().compileSb3(bytes)`)
 *       - Zig native CLI:`zig-out/bin/scratch2wasm <in.json> -o <out.wasm>`
 *                        (spawn + file I/O included, as a CLI user pays it)
 *
 *  2. Runtime throughput (ops/ms) of the generated modules executed through
 *     `instantiate()` from `src/runtime/instance.ts` (`ScratchWasmRuntime`)
 *     on general-purpose Scratch workloads: warp arithmetic loop, nested
 *     loops, list push + indexed sum, string join/length, recursive
 *     procedure. Each run starts at the green flag and steps until the
 *     thread count reaches zero; wall time from green-flag spawn to
 *     completion is measured (instantiation/JIT warmup is excluded).
 *
 * Zig runtime note: the Zig compiler emits only `{ wasm, metadataJson }`
 * (summary counts), while `instance.ts` needs a full `CompiledProject`
 * (project/scripts/constants/memory layout). The Zig port targets the same
 * host-import and memory ABI, so the Zig module is bridged in as
 * `{ ...tsCompiled, wasmBytes: zigWasm }` and every workload's result is
 * checked against the expected checksum for both compilers. Speedup is
 * only reported when both sides produce the expected result; mismatched
 * rows are flagged `MISMATCH` (their timings are not like-for-like).
 *
 * Usage (from `packages/wasm/`):
 *   bun run src/bench/bench-zig-compiler.ts [--compile-reps=N] [--runtime-reps=N] [--scale=N]
 *
 * The Zig artifacts are optional: if `zig-out/bin/scratch2wasm` or
 * `zig-out/bin/scratch2wasm_compiler.{mjs,wasm}` are missing (build them
 * with `zig build` / `zig build wasm`), the corresponding column is
 * reported as unavailable and the TS-only rows still run.
 */

import { spawnSync } from 'node:child_process'
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import { compileSb3, instantiate } from '../index'
import type { CompiledProject } from '../index'
import type { ScratchWasmRuntime } from '../runtime/instance'

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

function parseArgs(argv: string[]): { compileReps: number; runtimeReps: number; scale: number } {
  const flags = new Map<string, string>()
  for (const arg of argv) {
    const m = /^--([^=]+)(?:=(.*))?$/.exec(arg)
    if (m) flags.set(m[1]!, m[2] ?? '')
  }
  const intFlag = (name: string, fallback: number, min: number): number => {
    const raw = flags.get(name)
    if (raw === undefined || raw === '') return fallback
    const n = Number(raw)
    return Number.isFinite(n) && n >= min ? Math.floor(n) : fallback
  }
  const scaleRaw = Number(flags.get('scale') ?? '')
  return {
    compileReps: intFlag('compile-reps', 5, 1),
    runtimeReps: intFlag('runtime-reps', 5, 1),
    scale: Number.isFinite(scaleRaw) && scaleRaw > 0 ? scaleRaw : 1,
  }
}

const config = parseArgs(process.argv.slice(2))
const RUN_TIMEOUT_MS = 120_000
const MAX_STEPS = 1_000_000

const pkgRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..')
const zigCliPath = join(pkgRoot, 'zig-out/bin/scratch2wasm')
const zigWasmMjsPath = join(pkgRoot, 'zig-out/bin/scratch2wasm_compiler.mjs')
const zigWasmBinPath = join(pkgRoot, 'zig-out/bin/scratch2wasm_compiler.wasm')
const hasZigCli = existsSync(zigCliPath)
const hasZigWasmBridge = existsSync(zigWasmMjsPath) && existsSync(zigWasmBinPath)

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

function median(samples: number[]): number {
  const sorted = [...samples].sort((a, b) => a - b)
  const mid = sorted.length >> 1
  return sorted.length % 2 === 1 ? sorted[mid]! : (sorted[mid - 1]! + sorted[mid]!) / 2
}

function timeReps<T>(reps: number, fn: () => T): { medianMs: number; value: T } {
  const samples: number[] = []
  let value: T | undefined
  for (let i = 0; i < reps; i++) {
    const start = performance.now()
    value = fn()
    samples.push(performance.now() - start)
  }
  return { medianMs: median(samples), value: value as T }
}

function errorText(error: unknown): string {
  if (error instanceof Error) return (error.message || error.name).split('\n')[0] ?? error.name
  return String(error).split('\n')[0] ?? String(error)
}

const fmtMs = (ms: number | undefined): string => (ms === undefined ? '—' : ms.toFixed(2))
const fmtOps = (opsPerMs: number | undefined): string =>
  opsPerMs === undefined
    ? '—'
    : opsPerMs >= 10_000
      ? Math.round(opsPerMs).toLocaleString('en-US')
      : opsPerMs.toFixed(1)

// ---------------------------------------------------------------------------
// Scratch project builders (raw SB3 object form, as in `aot.test.ts`)
// ---------------------------------------------------------------------------

type Rec = Record<string, unknown>

interface BlockDraft extends Rec {
  _id: string
}

function makeBuilder(): (opcode: string, opts?: Rec) => BlockDraft {
  let counter = 0
  return (opcode: string, opts: Rec = {}): BlockDraft => {
    const id = `b${counter++}`
    return {
      _id: id,
      opcode,
      next: (opts.next as string | null) ?? null,
      parent: (opts.parent as string | null) ?? null,
      inputs: (opts.inputs as Rec) ?? {},
      fields: (opts.fields as Rec) ?? {},
      shadow: (opts.shadow as boolean) ?? false,
      topLevel: (opts.topLevel as boolean) ?? false,
      ...(opts.mutation ? { mutation: opts.mutation } : {}),
    } as BlockDraft
  }
}

type BlkFn = ReturnType<typeof makeBuilder>

/** Link blocks into a statement chain via `next` pointers. */
function chain(blocks: BlockDraft[]): void {
  for (let i = 0; i + 1 < blocks.length; i++) blocks[i]!.next = blocks[i + 1]!._id
}

/** Serialize drafts to an SB3 `blocks` dict, fixing `parent` from next/inputs. */
function assemble(blocks: BlockDraft[]): Rec {
  const dict: Rec = {}
  for (const b of blocks) {
    const { _id, ...rest } = b
    dict[_id] = rest
  }
  for (const b of blocks) {
    const rec = dict[b._id] as Rec
    const link = (childId: unknown): void => {
      if (typeof childId === 'string' && dict[childId]) (dict[childId] as Rec).parent = b._id
    }
    link(b.next)
    for (const value of Object.values(rec.inputs as Rec)) {
      if (Array.isArray(value) && value[0] === 2) link(value[1])
    }
  }
  return dict
}

const lit = (v: unknown): unknown[] => [3, [4, v]]
const inp = (id: string): unknown[] => [2, id]

function varReporter(blk: BlkFn, name: string, id: string): BlockDraft {
  return blk('data_variable', { fields: { VARIABLE: [name, id] } })
}

function setVarTo(blk: BlkFn, name: string, id: string, value: unknown[]): BlockDraft {
  return blk('data_setvariableto', {
    fields: { VARIABLE: [name, id] },
    inputs: { VALUE: value },
  })
}

function changeVarBy(blk: BlkFn, name: string, id: string, value: unknown[]): BlockDraft {
  return blk('data_changevariableby', {
    fields: { VARIABLE: [name, id] },
    inputs: { VALUE: value },
  })
}

function repeatBlock(blk: BlkFn, times: number, substackId: string): BlockDraft {
  return blk('control_repeat', { inputs: { TIMES: lit(times), SUBSTACK: inp(substackId) } })
}

function procMutation(
  proccode: string,
  args: Array<{ id: string; name: string; def: string }> = [],
  warp = false,
): Rec {
  return {
    proccode,
    argumentids: JSON.stringify(args.map((a) => a.id)),
    argumentnames: JSON.stringify(args.map((a) => a.name)),
    argumentdefaults: JSON.stringify(args.map((a) => a.def)),
    warp: warp ? 'true' : 'false',
  }
}

function stageTarget(blocks: Rec, variables: Rec = {}, lists: Rec = {}): Rec {
  return {
    isStage: true,
    name: 'Stage',
    variables,
    lists,
    broadcasts: {},
    blocks,
    currentCostume: 0,
    costumes: [
      {
        name: 'backdrop1',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: 'stagebg',
        md5ext: 'stagebg.svg',
        rotationCenterX: 240,
        rotationCenterY: 180,
      },
    ],
    sounds: [],
    volume: 100,
    layerOrder: 0,
    visible: true,
    x: 0,
    y: 0,
    size: 100,
    direction: 90,
    draggable: false,
    rotationStyle: "don't rotate",
  }
}

function spriteTarget(name: string, blocks: Rec, variables: Rec = {}, lists: Rec = {}): Rec {
  return {
    isStage: false,
    name,
    variables,
    lists,
    broadcasts: {},
    blocks,
    currentCostume: 0,
    costumes: [
      {
        name: 'costume1',
        bitmapResolution: 1,
        dataFormat: 'svg',
        assetId: `${name}c`,
        md5ext: `${name}c.svg`,
        rotationCenterX: 50,
        rotationCenterY: 50,
        width: 100,
        height: 100,
      },
    ],
    sounds: [],
    volume: 100,
    layerOrder: 1,
    visible: true,
    x: 0,
    y: 0,
    size: 100,
    direction: 90,
    draggable: false,
    rotationStyle: 'all around',
  }
}

function projectOf(...targets: Rec[]): Rec {
  return { targets, monitors: [], extensions: [] }
}

// ---------------------------------------------------------------------------
// Workloads
// ---------------------------------------------------------------------------

interface BuiltWorkload {
  raw: Rec
  /** Nominal operation count (loop iterations) used for ops/ms. */
  ops: number
  /** Canonical expected outcome string. */
  expected: string
  outcome: (rt: ScratchWasmRuntime) => string
}

interface Workload {
  name: string
  title: string
  make: (scale: number) => BuiltWorkload
}

const scaled = (base: number, scale: number): number => Math.max(1, Math.round(base * scale))

const WORKLOADS: Workload[] = [
  {
    name: 'warp-arith',
    title: 'warp arithmetic loop',
    make: (scale) => {
      const N = scaled(5_000_000, scale)
      const blk = makeBuilder()
      const vAcc = 'v-acc'
      const vI = 'v-i'
      const vT = 'v-t'
      // warp body: repeat N { t = i*3 - 1; acc += t; i += 1 }
      const iRep = varReporter(blk, 'i', vI)
      const mul = blk('operator_multiply', { inputs: { NUM1: inp(iRep._id), NUM2: lit(3) } })
      const sub = blk('operator_subtract', { inputs: { NUM1: inp(mul._id), NUM2: lit(1) } })
      const setT = setVarTo(blk, 't', vT, inp(sub._id))
      const tRep = varReporter(blk, 't', vT)
      const chAcc = changeVarBy(blk, 'acc', vAcc, inp(tRep._id))
      const chI = changeVarBy(blk, 'i', vI, lit(1))
      chain([setT, chAcc, chI])
      const rep = repeatBlock(blk, N, setT._id)
      const def = blk('procedures_definition', {
        topLevel: true,
        next: rep._id,
        mutation: procMutation('warp-loop', [], true),
      })
      const setAcc0 = setVarTo(blk, 'acc', vAcc, lit(0))
      const setI0 = setVarTo(blk, 'i', vI, lit(0))
      const call = blk('procedures_call', { mutation: procMutation('warp-loop', [], true) })
      chain([setAcc0, setI0, call])
      const hat = blk('event_whenflagclicked', { topLevel: true, next: setAcc0._id })
      const raw = projectOf(
        stageTarget({}),
        spriteTarget(
          'Sprite1',
          assemble([hat, setAcc0, setI0, call, def, rep, setT, chAcc, chI, iRep, mul, sub, tRep]),
          { [vAcc]: ['acc', 0], [vI]: ['i', 0], [vT]: ['t', 0] },
        ),
      )
      const expectedAcc = 3 * ((N * (N - 1)) / 2) - N
      return {
        raw,
        ops: N,
        expected: `acc=${expectedAcc} i=${N}`,
        outcome: (rt) => `acc=${String(rt.getVar('acc', 'Sprite1'))} i=${String(rt.getVar('i', 'Sprite1'))}`,
      }
    },
  },
  {
    name: 'nested-loop',
    title: 'nested loops (warp)',
    make: (scale) => {
      const OUT = scaled(2_000, scale)
      const IN = 2_500
      const blk = makeBuilder()
      const vAcc = 'v-acc'
      const vJ = 'v-j'
      // warp body: repeat OUT { j = 0; repeat IN { acc += j; j += 1 } }
      const jRep = varReporter(blk, 'j', vJ)
      const chAcc = changeVarBy(blk, 'acc', vAcc, inp(jRep._id))
      const chJ = changeVarBy(blk, 'j', vJ, lit(1))
      chain([chAcc, chJ])
      const inner = repeatBlock(blk, IN, chAcc._id)
      const setJ0 = setVarTo(blk, 'j', vJ, lit(0))
      chain([setJ0, inner])
      const outer = repeatBlock(blk, OUT, setJ0._id)
      const def = blk('procedures_definition', {
        topLevel: true,
        next: outer._id,
        mutation: procMutation('nested-loop', [], true),
      })
      const setAcc0 = setVarTo(blk, 'acc', vAcc, lit(0))
      const call = blk('procedures_call', { mutation: procMutation('nested-loop', [], true) })
      chain([setAcc0, call])
      const hat = blk('event_whenflagclicked', { topLevel: true, next: setAcc0._id })
      const raw = projectOf(
        stageTarget({}),
        spriteTarget(
          'Sprite1',
          assemble([hat, setAcc0, call, def, outer, setJ0, inner, chAcc, chJ, jRep]),
          { [vAcc]: ['acc', 0], [vJ]: ['j', 0] },
        ),
      )
      const expectedAcc = OUT * ((IN * (IN - 1)) / 2)
      return {
        raw,
        ops: OUT * IN,
        expected: `acc=${expectedAcc} j=${IN}`,
        outcome: (rt) => `acc=${String(rt.getVar('acc', 'Sprite1'))} j=${String(rt.getVar('j', 'Sprite1'))}`,
      }
    },
  },
  {
    name: 'list-push-sum',
    title: 'list push + indexed sum',
    make: (scale) => {
      const N = scaled(200_000, scale)
      const blk = makeBuilder()
      const lNums = 'l-nums'
      const vI = 'v-i'
      const vSum = 'v-sum'
      const vK = 'v-k'
      const delAll = blk('data_deletealloflist', { fields: { LIST: ['nums', lNums] } })
      const setI1 = setVarTo(blk, 'i', vI, lit(1))
      const iRep = varReporter(blk, 'i', vI)
      const add = blk('data_addtolist', {
        fields: { LIST: ['nums', lNums] },
        inputs: { ITEM: inp(iRep._id) },
      })
      const chI = changeVarBy(blk, 'i', vI, lit(1))
      chain([add, chI])
      const repPush = repeatBlock(blk, N, add._id)
      const setSum0 = setVarTo(blk, 'sum', vSum, lit(0))
      const setK1 = setVarTo(blk, 'k', vK, lit(1))
      const kRep = varReporter(blk, 'k', vK)
      const item = blk('data_itemoflist', {
        fields: { LIST: ['nums', lNums] },
        inputs: { INDEX: inp(kRep._id) },
      })
      const chSum = changeVarBy(blk, 'sum', vSum, inp(item._id))
      const chK = changeVarBy(blk, 'k', vK, lit(1))
      chain([chSum, chK])
      const repSum = repeatBlock(blk, N, chSum._id)
      chain([delAll, setI1, repPush, setSum0, setK1, repSum])
      const hat = blk('event_whenflagclicked', { topLevel: true, next: delAll._id })
      const raw = projectOf(
        stageTarget({}, {}, { [lNums]: ['nums', []] }),
        spriteTarget(
          'Sprite1',
          assemble([hat, delAll, setI1, repPush, add, chI, iRep, setSum0, setK1, repSum, chSum, chK, kRep, item]),
          { [vI]: ['i', 0], [vSum]: ['sum', 0], [vK]: ['k', 0] },
        ),
      )
      const expectedSum = (N * (N + 1)) / 2
      return {
        raw,
        ops: 2 * N,
        expected: `len=${N} sum=${expectedSum} last=${N}`,
        outcome: (rt) => {
          const list = rt.getList('nums')
          return `len=${list?.length ?? 'missing'} sum=${String(rt.getVar('sum', 'Sprite1'))} last=${String(list?.[list.length - 1])}`
        },
      }
    },
  },
  {
    name: 'string-join',
    title: 'string join + length',
    make: (scale) => {
      const N = scaled(100_000, scale)
      const blk = makeBuilder()
      const vS = 'v-s'
      const vLen = 'v-len'
      const setEmpty = setVarTo(blk, 's', vS, lit(''))
      const sRep = varReporter(blk, 's', vS)
      const abText = blk('text', { fields: { TEXT: ['ab', null] } })
      const join = blk('operator_join', {
        inputs: { STRING1: inp(sRep._id), STRING2: inp(abText._id) },
      })
      const setS = setVarTo(blk, 's', vS, inp(join._id))
      const rep = repeatBlock(blk, N, setS._id)
      const sRep2 = varReporter(blk, 's', vS)
      const length = blk('operator_length', { inputs: { STRING: inp(sRep2._id) } })
      const setLen = setVarTo(blk, 'len', vLen, inp(length._id))
      chain([setEmpty, rep, setLen])
      const hat = blk('event_whenflagclicked', { topLevel: true, next: setEmpty._id })
      const raw = projectOf(
        stageTarget({}),
        spriteTarget(
          'Sprite1',
          assemble([hat, setEmpty, rep, setS, sRep, abText, join, setLen, length, sRep2]),
          { [vS]: ['s', ''], [vLen]: ['len', 0] },
        ),
      )
      return {
        raw,
        ops: N,
        expected: `len=${2 * N} slen=${2 * N}`,
        outcome: (rt) =>
          `len=${String(rt.getVar('len', 'Sprite1'))} slen=${String(rt.getVar('s', 'Sprite1') ?? '').length}`,
      }
    },
  },
  {
    name: 'recursive-proc',
    title: 'recursive procedure',
    make: (scale) => {
      const D = 100
      const R = scaled(20_000, scale)
      const CODE = 'countdown %s'
      const mutation = procMutation(CODE, [{ id: 'arg-n', name: 'n', def: '0' }], false)
      const blk = makeBuilder()
      const vTotal = 'v-total'
      const argRep = (field: string): BlockDraft =>
        blk('procedures_argument_reporter_string_number', { fields: { VALUE: [field] } })
      // countdown(n): if n > 0 { total += n; countdown(n - 1) }
      const argGt = argRep('n')
      const gt = blk('operator_gt', { inputs: { OPERAND1: inp(argGt._id), OPERAND2: lit(0) } })
      const argAdd = argRep('n')
      const chTotal = changeVarBy(blk, 'total', vTotal, inp(argAdd._id))
      const argSub = argRep('n')
      const sub1 = blk('operator_subtract', { inputs: { NUM1: inp(argSub._id), NUM2: lit(1) } })
      const selfCall = blk('procedures_call', {
        mutation,
        inputs: { 'arg-n': inp(sub1._id) },
      })
      chain([chTotal, selfCall])
      const ifBlk = blk('control_if', {
        inputs: { CONDITION: inp(gt._id), SUBSTACK: inp(chTotal._id) },
      })
      const def = blk('procedures_definition', {
        topLevel: true,
        next: ifBlk._id,
        mutation,
      })
      const setTotal0 = setVarTo(blk, 'total', vTotal, lit(0))
      const callMain = blk('procedures_call', {
        mutation,
        inputs: { 'arg-n': lit(D) },
      })
      const repMain = repeatBlock(blk, R, callMain._id)
      chain([setTotal0, repMain])
      const hat = blk('event_whenflagclicked', { topLevel: true, next: setTotal0._id })
      const raw = projectOf(
        stageTarget({}),
        spriteTarget(
          'Sprite1',
          assemble([hat, setTotal0, repMain, callMain, def, ifBlk, gt, argGt, chTotal, selfCall, argAdd, argSub, sub1]),
          { [vTotal]: ['total', 0] },
        ),
      )
      const expectedTotal = R * ((D * (D + 1)) / 2)
      return {
        raw,
        ops: D * R,
        expected: `total=${expectedTotal}`,
        outcome: (rt) => `total=${String(rt.getVar('total', 'Sprite1'))}`,
      }
    },
  },
]

// ---------------------------------------------------------------------------
// Zig compilers
// ---------------------------------------------------------------------------

interface ZigWasmCompiler {
  compileSb3(input: Uint8Array): { wasm: Uint8Array; metadataJson: string }
}

async function loadZigWasmCompiler(): Promise<{ compiler: ZigWasmCompiler | null; error?: string }> {
  if (!hasZigWasmBridge) return { compiler: null }
  try {
    const mod = (await import(pathToFileURL(zigWasmMjsPath).href)) as {
      createScratch2WasmCompiler: (options?: {
        wasmBinary?: Uint8Array
      }) => Promise<ZigWasmCompiler>
    }
    const compiler = await mod.createScratch2WasmCompiler({
      wasmBinary: new Uint8Array(readFileSync(zigWasmBinPath)),
    })
    return { compiler }
  } catch (error) {
    return { compiler: null, error: errorText(error) }
  }
}

function compileWithZigCli(
  inputPath: string,
  outputPath: string,
  metaPath: string,
): Uint8Array {
  const result = spawnSync(zigCliPath, [inputPath, '-o', outputPath, '--meta', metaPath], {
    encoding: 'utf8',
  })
  if (result.error) throw result.error
  if (result.status !== 0) {
    throw new Error(
      `scratch2wasm exited ${result.status}: ${(result.stderr ?? '').trim() || 'no stderr'}`,
    )
  }
  return new Uint8Array(readFileSync(outputPath))
}

// ---------------------------------------------------------------------------
// Runtime driver
// ---------------------------------------------------------------------------

interface RunResult {
  ms: number
  outcome: string
  completed: boolean
}

function runOnce(compiled: CompiledProject, built: BuiltWorkload): RunResult {
  const rt = instantiate(compiled)
  try {
    rt.greenFlag()
    const start = performance.now()
    let steps = 0
    let completed = rt.host.threadCount === 0
    while (!completed) {
      if (steps >= MAX_STEPS) break
      rt.step()
      steps++
      completed = rt.host.threadCount === 0
      if (!completed && steps % 128 === 0 && performance.now() - start > RUN_TIMEOUT_MS) break
    }
    return { ms: performance.now() - start, outcome: built.outcome(rt), completed }
  } finally {
    rt.dispose()
  }
}

// ---------------------------------------------------------------------------
// Bench
// ---------------------------------------------------------------------------

interface CompileRow {
  name: string
  ops: number
  tsMs?: number
  zigWasmMs?: number
  zigCliMs?: number
  tsBytes: number
  zigBytes?: number
  error?: string
}

interface RuntimeRow {
  name: string
  ops: number
  tsOpsMs?: number
  zigOpsMs?: number
  tsStatus: string
  zigStatus: string
  tsMs?: number
  zigMs?: number
}

async function main(): Promise<number> {
  const bunVersion = (globalThis as { Bun?: { version?: string } }).Bun?.version
  console.log('scratch2wasm: TS compileSb3 vs Zig scratch2wasm benchmark')
  console.log(
    `runtime: ${process.version}${bunVersion ? ` (bun ${bunVersion})` : ''} | ` +
      `compile reps: ${config.compileReps} | runtime reps: ${config.runtimeReps} | scale: ${config.scale}`,
  )
  console.log(
    `zig cli:    ${hasZigCli ? zigCliPath : `missing (${zigCliPath}) — run \`zig build\``}`,
  )
  console.log(
    `zig wasm:   ${hasZigWasmBridge ? zigWasmMjsPath : `missing (${zigWasmMjsPath}) — run \`zig build wasm\``}`,
  )
  console.log('')

  const { compiler: zigWasmCompiler, error: zigWasmLoadError } = await loadZigWasmCompiler()
  if (zigWasmLoadError) console.log(`zig wasm bridge load unavailable: ${zigWasmLoadError}`)

  const tmpDir = mkdtempSync(join(tmpdir(), 'scratch2wasm-bench-'))
  const compileRows: CompileRow[] = []
  const runtimeRows: RuntimeRow[] = []
  let tsFailures = 0

  try {
    for (const workload of WORKLOADS) {
      const built = workload.make(config.scale)
      const bytes = new TextEncoder().encode(JSON.stringify(built.raw))
      const row: CompileRow = { name: workload.name, ops: built.ops, tsBytes: 0 }
      const errors: string[] = []

      // --- TS ---
      let tsCompiled: CompiledProject | undefined
      try {
        compileSb3(bytes) // warmup
        const timed = timeReps(config.compileReps, () => compileSb3(bytes))
        tsCompiled = timed.value
        row.tsMs = timed.medianMs
        row.tsBytes = tsCompiled.wasmBytes.byteLength
        if (!WebAssembly.validate(tsCompiled.wasmBytes)) errors.push('TS wasm failed validation')
      } catch (error) {
        errors.push(`TS compile: ${errorText(error)}`)
      }

      // --- Zig WASM bridge ---
      let zigWasmFromBridge: Uint8Array | undefined
      if (zigWasmCompiler) {
        try {
          zigWasmCompiler.compileSb3(bytes) // warmup
          const timed = timeReps(config.compileReps, () => zigWasmCompiler.compileSb3(bytes))
          row.zigWasmMs = timed.medianMs
          zigWasmFromBridge = timed.value.wasm
          if (!WebAssembly.validate(zigWasmFromBridge)) {
            errors.push('Zig-WASM wasm failed validation')
            zigWasmFromBridge = undefined
          }
        } catch (error) {
          errors.push(`Zig-WASM compile: ${errorText(error)}`)
        }
      }

      // --- Zig native CLI (includes process spawn + file I/O) ---
      let zigWasmFromCli: Uint8Array | undefined
      if (hasZigCli) {
        try {
          const inputPath = join(tmpDir, `${workload.name}.json`)
          const outputPath = join(tmpDir, `${workload.name}.wasm`)
          const metaPath = join(tmpDir, `${workload.name}.meta.json`)
          writeFileSync(inputPath, bytes)
          compileWithZigCli(inputPath, outputPath, metaPath) // warmup
          const samples: number[] = []
          for (let i = 0; i < config.compileReps; i++) {
            const start = performance.now()
            zigWasmFromCli = compileWithZigCli(inputPath, outputPath, metaPath)
            samples.push(performance.now() - start)
          }
          row.zigCliMs = median(samples)
          if (!WebAssembly.validate(zigWasmFromCli)) {
            errors.push('Zig-CLI wasm failed validation')
            zigWasmFromCli = undefined
          }
        } catch (error) {
          errors.push(`Zig-CLI compile: ${errorText(error)}`)
        }
      }

      // Prefer the native CLI module for the runtime comparison (it is the
      // shipped artifact); fall back to the WASM-bridge module.
      const zigWasm = zigWasmFromCli ?? zigWasmFromBridge
      const zigSource = zigWasmFromCli ? 'cli' : zigWasmFromBridge ? 'wasm-bridge' : undefined
      if (zigWasm) row.zigBytes = zigWasm.byteLength

      compileRows.push(row)
      if (errors.length > 0) {
        for (const e of errors) console.log(`[${workload.name}] ${e}`)
        if (errors.some((e) => e.startsWith('TS '))) tsFailures++
      }

      // --- Runtime ---
      const runtimeRow: RuntimeRow = {
        name: workload.name,
        ops: built.ops,
        tsStatus: '—',
        zigStatus: '—',
      }

      const benchRuntime = (
        compiled: CompiledProject,
      ): { status: string; opsPerMs?: number; ms?: number } => {
        let validation: RunResult
        try {
          validation = runOnce(compiled, built) // also warms the wasm JIT
        } catch (error) {
          return { status: `error: ${errorText(error)}` }
        }
        if (!validation.completed) return { status: 'error: did not finish' }
        const status =
          validation.outcome === built.expected
            ? 'ok'
            : `MISMATCH (got ${validation.outcome}; want ${built.expected})`
        const samples: number[] = []
        for (let i = 0; i < config.runtimeReps; i++) {
          const run = runOnce(compiled, built)
          if (!run.completed) return { status: 'error: did not finish' }
          samples.push(run.ms)
        }
        const ms = median(samples)
        return { status, ms, opsPerMs: built.ops / ms }
      }

      if (tsCompiled) {
        const result = benchRuntime(tsCompiled)
        runtimeRow.tsStatus = result.status
        runtimeRow.tsMs = result.ms
        runtimeRow.tsOpsMs = result.opsPerMs
        if (result.status !== 'ok') tsFailures++
      }

      if (tsCompiled && zigWasm) {
        // Bridge the Zig module into instance.ts via the TS CompiledProject
        // metadata (same host ABI/layout; see header note).
        const zigCompiled: CompiledProject = { ...tsCompiled, wasmBytes: zigWasm }
        const result = benchRuntime(zigCompiled)
        runtimeRow.zigStatus = zigSource
          ? `${result.status} [${zigSource}]`
          : result.status
        runtimeRow.zigMs = result.ms
        runtimeRow.zigOpsMs = result.opsPerMs
      }

      runtimeRows.push(runtimeRow)
    }
  } finally {
    rmSync(tmpDir, { recursive: true, force: true })
  }

  console.log('')
  console.log('== Compile time (median ms; identical input bytes) ==')
  console.log(
    `${'workload'.padEnd(16)} ${'ops'.padStart(9)} ${'TS'.padStart(10)} ${'Zig-WASM'.padStart(10)} ${'Zig-CLI*'.padStart(10)} ${'TS wasm B'.padStart(11)} ${'Zig wasm B'.padStart(11)}`,
  )
  for (const r of compileRows) {
    console.log(
      `${r.name.padEnd(16)} ${r.ops.toLocaleString('en-US').padStart(9)} ${fmtMs(r.tsMs).padStart(10)} ${fmtMs(r.zigWasmMs).padStart(10)} ${fmtMs(r.zigCliMs).padStart(10)} ${r.tsBytes.toLocaleString('en-US').padStart(11)} ${(r.zigBytes === undefined ? '—' : r.zigBytes.toLocaleString('en-US')).padStart(11)}`,
    )
  }
  console.log('* Zig-CLI includes process spawn and file I/O.')

  console.log('')
  console.log('== Runtime throughput (median ops/ms, green flag -> done) ==')
  console.log(
    `${'workload'.padEnd(16)} ${'ops'.padStart(9)} ${'TS ops/ms'.padStart(12)} ${'Zig ops/ms'.padStart(12)} ${'speedup'.padStart(9)}  result`,
  )
  for (const r of runtimeRows) {
    const bothOk = r.tsStatus === 'ok' && r.zigStatus.startsWith('ok')
    const speedup =
      bothOk && r.tsOpsMs !== undefined && r.zigOpsMs !== undefined
        ? `${(r.zigOpsMs / r.tsOpsMs).toFixed(2)}x`
        : 'n/a'
    console.log(
      `${r.name.padEnd(16)} ${r.ops.toLocaleString('en-US').padStart(9)} ${fmtOps(r.tsOpsMs).padStart(12)} ${fmtOps(r.zigOpsMs).padStart(12)} ${speedup.padStart(9)}  TS: ${r.tsStatus}; Zig: ${r.zigStatus}`,
    )
  }
  console.log('')
  console.log('Notes:')
  console.log('- Speedup (Zig/TS) is shown only when both results match the expected checksum.')
  console.log('- Zig runtime modules run via { ...TS CompiledProject, wasmBytes: zigWasm } (see header).')
  console.log('- TS errors fail the bench (exit 1); Zig mismatches/unavailability are reported only.')

  return tsFailures > 0 ? 1 : 0
}

process.exit(await main())
