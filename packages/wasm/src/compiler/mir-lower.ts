import { Instr, ValType, type ValType as ValTypeT } from '../wasm/encoder'

export interface MirIntRange {
  min: number
  max: number
}

export interface MirVarFacts {
  type_mask: number
  int_range?: MirIntRange | null
  is_cloud?: boolean
  is_monitored_slider?: boolean
}

export interface MirVariable {
  id: number
  name: string
  scratch_id: string
  scope: 'global' | 'sprite'
  initial_number?: number
  facts?: MirVarFacts
}

export interface MirList {
  id: number
  name: string
  scratch_id: string
  scope: 'global' | 'sprite'
  facts?: {
    dense_numeric?: boolean
    elem_mask?: number
  }
}

export interface MirValueResult {
  id: number
  mask: number
  ty: string
}

export interface MirOpPayload {
  op: string
  data: unknown
}

export interface MirOpNode {
  effects: number
  op: MirOpPayload
  results?: MirValueResult[]
}

export interface MirRegion {
  ops: MirOpNode[]
}

export interface MirProcedure {
  id: number
  proccode: number
  warp: boolean
  params: unknown[]
  body: MirRegion
  may_yield?: boolean
  is_recursive?: boolean
}

export interface MirTarget {
  id: number
  name: string
  kind: 'stage' | 'sprite'
  variables: MirVariable[]
  lists: MirList[]
  procedures: MirProcedure[]
}

export interface MirModule {
  name: string
  strings: string[]
  targets: MirTarget[]
}

/**
 * Emscripten module interface exported by `packages/xyo-mir` when built with
 * `-DXYO_MIR_BUILD_WASM=ON` (`xyo_mir_wasm.mjs`).
 */
export interface XyoMirWasmModule {
  HEAPU8: Uint8Array
  UTF8ToString(ptr: number): string
  _malloc(size: number): number
  _free(ptr: number): void
  _xyo_mir_optimize_sb3_json(dataPtr: number, length: number): number
  _xyo_mir_last_error?(): number
}

/** Function that parses and optimizes SB3 bytes into an xyo-mir Module JSON object. */
export type MirOptimizer = (sb3Bytes: Uint8Array) => MirModule | Promise<MirModule>

/** Wrap a loaded `xyo_mir_wasm` Emscripten module as a `MirOptimizer` for `compileSb3Async`. */
export function createXyoMirWasmOptimizer(module: XyoMirWasmModule): MirOptimizer {
  return (sb3Bytes: Uint8Array): MirModule => {
    const ptr = module._malloc(Math.max(sb3Bytes.byteLength, 1))
    if (!ptr) throw new Error('xyo-mir: WASM allocation failed')
    try {
      module.HEAPU8.set(sb3Bytes, ptr)
      const outPtr = module._xyo_mir_optimize_sb3_json(ptr, sb3Bytes.byteLength)
      if (!outPtr) {
        const errPtr = module._xyo_mir_last_error?.() ?? 0
        const msg = errPtr ? module.UTF8ToString(errPtr) : 'optimization failed'
        throw new Error(`xyo-mir: ${msg}`)
      }
      return JSON.parse(module.UTF8ToString(outPtr)) as MirModule
    } finally {
      module._free(ptr)
    }
  }
}

export interface MirMemoryVarRef {
  slot: number
  isStage: boolean
}

export interface MirMemoryListRef {
  slot: number
  numericOnly: boolean
}

export interface MirLowerContext {
  targetIndex: number
  proccode: string
  isWarp: boolean
  argCount: number
  stageVarBase: number
  listHeaderBase: number
  warpTickImportIdx: number
  listAddFuncIdx: number
  valToNumberFuncIdx: number
  numCanonicalFuncIdx: number
  resolveVar: (scratchId: string, name: string) => MirMemoryVarRef | null
  resolveList: (scratchId: string, name: string) => MirMemoryListRef | null
}

const I32_MIN = -2147483648
const I32_MAX = 2147483647

interface Range {
  lo: number
  hi: number
}

function fitsI32(r: Range | undefined): r is Range {
  return (
    r !== undefined &&
    Number.isInteger(r.lo) &&
    Number.isInteger(r.hi) &&
    r.lo >= I32_MIN &&
    r.hi <= I32_MAX &&
    r.lo <= r.hi
  )
}

function unionRange(a: Range | undefined, b: Range | undefined): Range | undefined {
  if (!a) return b
  if (!b) return a
  return { lo: Math.min(a.lo, b.lo), hi: Math.max(a.hi, b.hi) }
}

function addRange(a: Range | undefined, b: Range | undefined): Range | undefined {
  if (!a || !b) return undefined
  const lo = a.lo + b.lo
  const hi = a.hi + b.hi
  if (lo < I32_MIN || hi > I32_MAX) return undefined
  return { lo, hi }
}

function subRange(a: Range | undefined, b: Range | undefined): Range | undefined {
  if (!a || !b) return undefined
  const lo = a.lo - b.hi
  const hi = a.hi - b.lo
  if (lo < I32_MIN || hi > I32_MAX) return undefined
  return { lo, hi }
}

function mulRange(a: Range | undefined, b: Range | undefined): Range | undefined {
  if (!a || !b) return undefined
  const c1 = a.lo * b.lo
  const c2 = a.lo * b.hi
  const c3 = a.hi * b.lo
  const c4 = a.hi * b.hi
  const lo = Math.min(c1, c2, c3, c4)
  const hi = Math.max(c1, c2, c3, c4)
  if (lo < I32_MIN || hi > I32_MAX) return undefined
  return { lo, hi }
}

function computeMagicDivU32(
  divisor: number,
  maxDividend: number,
): { magic: bigint; shift: number } | null {
  if (!Number.isInteger(divisor) || divisor < 2 || maxDividend < 0 || maxDividend > I32_MAX) {
    return null
  }
  const D = BigInt(divisor)
  const X = BigInt(maxDividend)
  const k = Math.ceil(Math.log2(divisor))
  const shift = 32 + k
  if (shift >= 64) return null
  const S = 1n << BigInt(shift)
  const M = (S + D - 1n) / D
  const E = M * D - S
  if (M * X >= 1n << 64n) return null
  if (E * X >= S) return null
  return { magic: M, shift }
}

interface MirProcAnalysis {
  usedVars: Set<number>
  writtenVars: Set<number>
  usedLists: Set<number>
  i32Vars: Set<number>
  mustDefOnEntry: Set<number>
  varRanges: Map<number, Range>
  valRanges: Map<number, Range>
  constValues: Map<number, number>
}

function collectUsedAndCheckSupported(
  region: MirRegion,
  usedVars: Set<number>,
  writtenVars: Set<number>,
  usedLists: Set<number>,
): boolean {
  for (const node of region.ops) {
    const kind = node.op.op
    const data = node.op.data as Record<string, unknown> | number | number[]
    switch (kind) {
      case 'const_f64':
      case 'const_i64':
      case 'const_bool':
        break
      case 'var_get_f64':
      case 'var_get':
        usedVars.add(Number(data))
        break
      case 'var_set_f64':
      case 'var_set': {
        const v = Number((data as { var: number }).var)
        usedVars.add(v)
        writtenVars.add(v)
        break
      }
      case 'f64_add':
      case 'f64_sub':
      case 'f64_mul':
      case 'f64_div':
      case 'sc_add':
      case 'sc_sub':
      case 'sc_mul':
      case 'sc_mod':
      case 'f64_eq':
      case 'f64_lt':
      case 'f64_gt':
      case 'f64_le':
      case 'f64_ge':
      case 'sc_eq':
      case 'bool_or':
      case 'bool_and':
      case 'bool_not':
      case 'ctrl_yield_values':
        break
      case 'list_delete_all':
      case 'list_push':
      case 'list_get':
        usedLists.add(Number((data as { list: number }).list))
        break
      case 'ctrl_repeat': {
        const d = data as { body: MirRegion; init_args?: unknown[] }
        if (d.init_args && d.init_args.length > 0) return false
        if (!collectUsedAndCheckSupported(d.body, usedVars, writtenVars, usedLists)) return false
        break
      }
      case 'ctrl_while': {
        const d = data as { cond_region: MirRegion; body_region: MirRegion; init_args?: unknown[] }
        if (d.init_args && d.init_args.length > 0) return false
        if (!collectUsedAndCheckSupported(d.cond_region, usedVars, writtenVars, usedLists))
          return false
        if (!collectUsedAndCheckSupported(d.body_region, usedVars, writtenVars, usedLists))
          return false
        break
      }
      case 'ctrl_if': {
        const d = data as { then_region: MirRegion; else_region?: MirRegion | null }
        if (!collectUsedAndCheckSupported(d.then_region, usedVars, writtenVars, usedLists))
          return false
        if (
          d.else_region &&
          !collectUsedAndCheckSupported(d.else_region, usedVars, writtenVars, usedLists)
        ) {
          return false
        }
        break
      }
      default:
        return false
    }
  }
  return true
}

function findMustDefBeforeRead(region: MirRegion): Set<number> {
  const defBeforeRead = new Set<number>()
  const readFirst = new Set<number>()
  const scan = (r: MirRegion, unconditional: boolean) => {
    for (const op of r.ops) {
      const k = op.op.op
      const d = op.op.data as any
      if (k === 'var_get_f64' || k === 'var_get') {
        const vid = Number(d)
        if (!defBeforeRead.has(vid)) readFirst.add(vid)
      } else if (k === 'var_set_f64' || k === 'var_set') {
        const vid = Number(d.var)
        if (unconditional && !readFirst.has(vid)) defBeforeRead.add(vid)
      } else if (k === 'ctrl_if') {
        scan(d.then_region, false)
        if (d.else_region) scan(d.else_region, false)
      } else if (k === 'ctrl_repeat') {
        scan(d.body, false)
      } else if (k === 'ctrl_while') {
        scan(d.cond_region, false)
        scan(d.body_region, false)
      }
    }
  }
  scan(region, true)
  return defBeforeRead
}

/**
 * Abstract interpretation over structured MIR regions to prove closed i32
 * intervals for SSA values and variables (handles constant-trip induction
 * `v = v + c`, bounded modulo `v = expr mod D`, and bounded while counters).
 */
function analyzeMirProc(target: MirTarget, proc: MirProcedure): MirProcAnalysis | null {
  const usedVars = new Set<number>()
  const writtenVars = new Set<number>()
  const usedLists = new Set<number>()
  if (!collectUsedAndCheckSupported(proc.body, usedVars, writtenVars, usedLists)) {
    return null
  }

  const valRanges = new Map<number, Range>()
  const constValues = new Map<number, number>()
  const varRanges = new Map<number, Range>()
  let widenMod = false

  const evalOp = (node: MirOpNode, curVars: Map<number, Range | undefined>): void => {
    const kind = node.op.op
    const resId = node.results?.[0]?.id
    const data = node.op.data as any

    const setVal = (r: Range | undefined) => {
      if (resId === undefined) return
      if (fitsI32(r)) valRanges.set(resId, r)
      else valRanges.delete(resId)
    }

    switch (kind) {
      case 'const_f64':
      case 'const_i64': {
        const n = Number(data)
        if (resId !== undefined) constValues.set(resId, n)
        if (Number.isInteger(n) && n >= I32_MIN && n <= I32_MAX) {
          setVal({ lo: n, hi: n })
        } else {
          setVal(undefined)
        }
        break
      }
      case 'var_get_f64':
      case 'var_get': {
        const vid = Number(data)
        setVal(curVars.get(vid))
        break
      }
      case 'var_set_f64':
      case 'var_set': {
        const vid = Number(data.var)
        const r = valRanges.get(Number(data.value))
        curVars.set(vid, fitsI32(r) ? r : undefined)
        break
      }
      case 'f64_add':
      case 'sc_add': {
        const [a, b] = data as [number, number]
        setVal(addRange(valRanges.get(a), valRanges.get(b)))
        break
      }
      case 'f64_sub':
      case 'sc_sub': {
        const [a, b] = data as [number, number]
        setVal(subRange(valRanges.get(a), valRanges.get(b)))
        break
      }
      case 'f64_mul':
      case 'sc_mul': {
        const [a, b] = data as [number, number]
        setVal(mulRange(valRanges.get(a), valRanges.get(b)))
        break
      }
      case 'sc_mod': {
        const [a, b] = data as [number, number]
        const ar = valRanges.get(a)
        const br = valRanges.get(b)
        const bConst = constValues.get(b)
        if (
          bConst !== undefined &&
          Number.isInteger(bConst) &&
          bConst >= 1 &&
          bConst <= I32_MAX &&
          ar
        ) {
          const hi = widenMod ? bConst - 1 : Math.min(bConst - 1, ar.lo >= 0 ? ar.hi : bConst - 1)
          setVal({ lo: 0, hi })
        } else if (ar && br && ar.lo >= 0 && br.lo >= 1) {
          setVal({ lo: 0, hi: Math.min(ar.hi, br.hi - 1) })
        } else {
          setVal(undefined)
        }
        break
      }
      case 'list_get': {
        setVal(undefined)
        break
      }
      case 'ctrl_if': {
        const thenVars = new Map(curVars)
        const elseVars = new Map(curVars)
        evalRegion(data.then_region, thenVars)
        if (data.else_region) evalRegion(data.else_region, elseVars)
        for (const vid of usedVars) {
          const t = thenVars.get(vid)
          const e = elseVars.get(vid)
          curVars.set(vid, t && e ? unionRange(t, e) : undefined)
        }
        break
      }
      case 'ctrl_repeat': {
        const countConst = constValues.get(Number(data.count))
        const trips =
          countConst !== undefined && Number.isInteger(countConst) && countConst >= 0
            ? countConst
            : null
        const body: MirRegion = data.body
        const entryVars = new Map(curVars)

        // Identify simple additive induction variables in this repeat body: v = v + constStep
        const inductionSteps = new Map<number, number>()
        if (trips !== null) {
          const writesInBody = new Map<number, number>()
          const countWrites = (r: MirRegion) => {
            for (const op of r.ops) {
              if (op.op.op === 'var_set_f64' || op.op.op === 'var_set') {
                const vid = Number((op.op.data as any).var)
                writesInBody.set(vid, (writesInBody.get(vid) ?? 0) + 1)
              } else if (op.op.op === 'ctrl_if') {
                countWrites((op.op.data as any).then_region)
                if ((op.op.data as any).else_region) countWrites((op.op.data as any).else_region)
              } else if (op.op.op === 'ctrl_repeat') {
                countWrites((op.op.data as any).body)
              } else if (op.op.op === 'ctrl_while') {
                countWrites((op.op.data as any).body_region)
              }
            }
          }
          countWrites(body)

          const opById = new Map<number, MirOpNode>()
          for (const op of body.ops) {
            const id = op.results?.[0]?.id
            if (id !== undefined) opById.set(id, op)
          }
          for (const op of body.ops) {
            if (op.op.op === 'var_set_f64' || op.op.op === 'var_set') {
              const vid = Number((op.op.data as any).var)
              if ((writesInBody.get(vid) ?? 0) !== 1) continue
              const rhs = opById.get(Number((op.op.data as any).value))
              if (rhs && (rhs.op.op === 'f64_add' || rhs.op.op === 'sc_add')) {
                const [la, lb] = rhs.op.data as [number, number]
                const opA = opById.get(la)
                const opB = opById.get(lb)
                const stepB =
                  constValues.get(lb) ??
                  (opB?.op.op === 'const_f64' ? Number(opB.op.data) : undefined)
                const stepA =
                  constValues.get(la) ??
                  (opA?.op.op === 'const_f64' ? Number(opA.op.data) : undefined)
                if (
                  opA &&
                  (opA.op.op === 'var_get_f64' || opA.op.op === 'var_get') &&
                  Number(opA.op.data) === vid &&
                  stepB !== undefined &&
                  Number.isInteger(stepB)
                ) {
                  inductionSteps.set(vid, stepB)
                } else if (
                  opB &&
                  (opB.op.op === 'var_get_f64' || opB.op.op === 'var_get') &&
                  Number(opB.op.data) === vid &&
                  stepA !== undefined &&
                  Number.isInteger(stepA)
                ) {
                  inductionSteps.set(vid, stepA)
                }
              }
            }
            if (op.op.op === 'ctrl_if' && !(op.op.data as any).else_region) {
              const thenOps: MirOpNode[] = (op.op.data as any).then_region.ops
              const thenById = new Map(opById)
              for (const top of thenOps) {
                const id = top.results?.[0]?.id
                if (id !== undefined) thenById.set(id, top)
              }
              for (const top of thenOps) {
                if (top.op.op === 'var_set_f64' || top.op.op === 'var_set') {
                  const vid = Number((top.op.data as any).var)
                  if ((writesInBody.get(vid) ?? 0) !== 1) continue
                  const rhs = thenById.get(Number((top.op.data as any).value))
                  if (rhs && (rhs.op.op === 'f64_add' || rhs.op.op === 'sc_add')) {
                    const [la, lb] = rhs.op.data as [number, number]
                    const opA = thenById.get(la)
                    const opB = thenById.get(lb)
                    const stepB =
                      constValues.get(lb) ??
                      (opB?.op.op === 'const_f64' ? Number(opB.op.data) : undefined)
                    if (
                      opA &&
                      (opA.op.op === 'var_get_f64' || opA.op.op === 'var_get') &&
                      Number(opA.op.data) === vid &&
                      stepB !== undefined &&
                      Number.isInteger(stepB)
                    ) {
                      inductionSteps.set(vid, stepB)
                    }
                  }
                }
              }
            }
          }
        }

        const loopVars = new Map(entryVars)
        for (const [vid, step] of inductionSteps) {
          const er = entryVars.get(vid)
          if (er && trips !== null) {
            const end1 = er.lo + step * trips
            const end2 = er.hi + step * trips
            const lo = Math.min(er.lo, er.hi, end1, end2)
            const hi = Math.max(er.lo, er.hi, end1, end2)
            if (lo >= I32_MIN && hi <= I32_MAX) {
              loopVars.set(vid, { lo, hi })
            } else {
              loopVars.set(vid, undefined)
            }
          }
        }

        const mustDefLocal = findMustDefBeforeRead(body)
        const prevWiden = widenMod
        for (let iter = 0; iter < 8; iter++) {
          if (iter >= 2) widenMod = true
          const before = new Map(loopVars)
          const trial = new Map(loopVars)
          evalRegion(body, trial)
          let changed = false
          for (const vid of usedVars) {
            if (inductionSteps.has(vid)) continue
            const prev = before.get(vid)
            const next = trial.get(vid)
            const merged =
              prev && next
                ? unionRange(prev, next)
                : !prev && next && mustDefLocal.has(vid)
                  ? next
                  : undefined
            if (merged?.lo !== prev?.lo || merged?.hi !== prev?.hi) {
              loopVars.set(vid, merged)
              changed = true
            }
          }
          if (!changed) break
        }
        const finalCheck = new Map(loopVars)
        evalRegion(body, finalCheck)
        widenMod = prevWiden
        for (const vid of usedVars) {
          const prev = loopVars.get(vid)
          const post = finalCheck.get(vid)
          curVars.set(
            vid,
            prev && post
              ? unionRange(prev, post)
              : !prev && post && mustDefLocal.has(vid)
                ? post
                : undefined,
          )
        }
        break
      }
      case 'ctrl_while': {
        const condOps: MirOpNode[] = data.cond_region.ops
        const bodyOps: MirOpNode[] = data.body_region.ops
        const entryVars = new Map(curVars)
        const loopVars = new Map(entryVars)

        const condById = new Map<number, MirOpNode>()
        for (const cop of condOps) {
          const id = cop.results?.[0]?.id
          if (id !== undefined) condById.set(id, cop)
        }
        const boundedWhileVars = new Map<number, Range>()
        for (const cop of condOps) {
          if (cop.op.op === 'f64_gt') {
            const [lhsId, rhsId] = cop.op.data as [number, number]
            const lhs = condById.get(lhsId)
            const rhs = condById.get(rhsId)
            if (
              lhs?.op.op === 'f64_mul' &&
              rhs &&
              (rhs.op.op === 'var_get_f64' || rhs.op.op === 'var_get')
            ) {
              const [m1, m2] = lhs.op.data as [number, number]
              const om1 = condById.get(m1)
              const om2 = condById.get(m2)
              if (
                om1 &&
                om2 &&
                (om1.op.op === 'var_get_f64' || om1.op.op === 'var_get') &&
                (om2.op.op === 'var_get_f64' || om2.op.op === 'var_get') &&
                Number(om1.op.data) === Number(om2.op.data)
              ) {
                const dVar = Number(om1.op.data)
                const nVar = Number(rhs.op.data)
                const dInit = entryVars.get(dVar)
                const nRange = entryVars.get(nVar)
                if (
                  dInit &&
                  dInit.lo >= 1 &&
                  nRange &&
                  nRange.lo >= 0 &&
                  nRange.hi <= 1_000_000_000
                ) {
                  let dWrites = 0
                  let dStepOne = false
                  const bodyById = new Map<number, MirOpNode>()
                  for (const bop of bodyOps) {
                    const id = bop.results?.[0]?.id
                    if (id !== undefined) bodyById.set(id, bop)
                  }
                  for (const bop of bodyOps) {
                    if (bop.op.op === 'var_set_f64' || bop.op.op === 'var_set') {
                      if (Number((bop.op.data as any).var) === dVar) {
                        dWrites++
                        const rhsAdd = bodyById.get(Number((bop.op.data as any).value))
                        if (rhsAdd && (rhsAdd.op.op === 'f64_add' || rhsAdd.op.op === 'sc_add')) {
                          const [a, b] = rhsAdd.op.data as [number, number]
                          const oa = bodyById.get(a)
                          const ob = bodyById.get(b)
                          const cb =
                            constValues.get(b) ??
                            (ob?.op.op === 'const_f64' ? Number(ob.op.data) : undefined)
                          if (
                            oa &&
                            (oa.op.op === 'var_get_f64' || oa.op.op === 'var_get') &&
                            Number(oa.op.data) === dVar &&
                            cb === 1
                          ) {
                            dStepOne = true
                          }
                        }
                      }
                    }
                  }
                  if (dWrites === 1 && dStepOne) {
                    const maxD = Math.floor(Math.sqrt(nRange.hi)) + 2
                    boundedWhileVars.set(dVar, { lo: dInit.lo, hi: Math.max(dInit.hi, maxD) })
                  }
                }
              }
            }
          }
        }

        for (const [vid, r] of boundedWhileVars) loopVars.set(vid, r)

        for (let iter = 0; iter < 6; iter++) {
          const before = new Map(loopVars)
          const trial = new Map(loopVars)
          evalRegion(data.cond_region, trial)
          evalRegion(data.body_region, trial)
          let changed = false
          for (const vid of usedVars) {
            if (boundedWhileVars.has(vid)) continue
            const prev = before.get(vid)
            const next = trial.get(vid)
            const merged = prev && next ? unionRange(prev, next) : undefined
            if (merged?.lo !== prev?.lo || merged?.hi !== prev?.hi) {
              loopVars.set(vid, merged)
              changed = true
            }
          }
          if (!changed) break
        }
        const condFinal = new Map(loopVars)
        evalRegion(data.cond_region, condFinal)
        evalRegion(data.body_region, condFinal)
        for (const vid of usedVars) {
          const prev = loopVars.get(vid)
          const post = condFinal.get(vid)
          curVars.set(vid, prev && post ? unionRange(prev, post) : undefined)
        }
        break
      }
    }
  }

  const evalRegion = (region: MirRegion, curVars: Map<number, Range | undefined>): void => {
    for (const op of region.ops) evalOp(op, curVars)
  }

  const curVars = new Map<number, Range | undefined>()
  evalRegion(proc.body, curVars)

  const mustDefOnEntry = findMustDefBeforeRead(proc.body)

  const allWritesI32 = new Map<number, boolean>()
  for (const vid of usedVars) allWritesI32.set(vid, true)

  const checkWrites = (r: MirRegion): void => {
    for (const node of r.ops) {
      const k = node.op.op
      const d = node.op.data as any
      if (k === 'var_set_f64' || k === 'var_set') {
        const vid = Number(d.var)
        if (!fitsI32(valRanges.get(Number(d.value)))) {
          allWritesI32.set(vid, false)
        }
      } else if (k === 'ctrl_repeat') {
        checkWrites(d.body)
      } else if (k === 'ctrl_while') {
        checkWrites(d.cond_region)
        checkWrites(d.body_region)
      } else if (k === 'ctrl_if') {
        checkWrites(d.then_region)
        if (d.else_region) checkWrites(d.else_region)
      }
    }
  }
  checkWrites(proc.body)

  const i32Vars = new Set<number>()
  for (const vid of usedVars) {
    const endRange = curVars.get(vid)
    // Only promote to an i32 local when the variable is definitely written before
    // any read on entry (so arbitrary float entry values are never truncated) AND
    // every write in the procedure produces a proven i32 range.
    if (
      mustDefOnEntry.has(vid) &&
      writtenVars.has(vid) &&
      allWritesI32.get(vid) &&
      fitsI32(endRange)
    ) {
      i32Vars.add(vid)
      varRanges.set(vid, endRange)
    }
  }

  for (const vid of usedVars) {
    if (!target.variables.some((v) => v.id === vid)) return null
  }

  return {
    usedVars,
    writtenVars,
    usedLists,
    i32Vars,
    mustDefOnEntry,
    varRanges,
    valRanges,
    constValues,
  }
}

/**
 * Attempt to lower an optimized xyo-mir warp procedure directly into
 * scratch2wasm's native WASM function format, sharing scratch2wasm's linear
 * memory layout and watchdog semantics.
 */
export function tryLowerMirDirectProcedure(
  mirModule: MirModule,
  ctx: MirLowerContext,
): { locals: ValTypeT[]; body: number[] } | null {
  if (ctx.argCount !== 0) return null
  const mirTarget = mirModule.targets[ctx.targetIndex]
  if (!mirTarget) return null

  const mirProc = mirTarget.procedures.find((p) => mirModule.strings[p.proccode] === ctx.proccode)
  if (!mirProc || !mirProc.warp || mirProc.may_yield) return null

  const analysis = analyzeMirProc(mirTarget, mirProc)
  if (!analysis) return null

  const varMap = new Map<number, MirMemoryVarRef>()
  for (const vid of analysis.usedVars) {
    const mv = mirTarget.variables.find((v) => v.id === vid)
    if (!mv) return null
    const ref = ctx.resolveVar(mv.scratch_id, mv.name)
    if (!ref || !ref.isStage) return null
    varMap.set(vid, ref)
  }

  const listMap = new Map<number, MirMemoryListRef>()
  for (const lid of analysis.usedLists) {
    const ml = mirTarget.lists.find((l) => l.id === lid)
    if (!ml) return null
    const ref = ctx.resolveList(ml.scratch_id, ml.name)
    if (!ref) return null
    listMap.set(lid, ref)
  }

  const locals: ValTypeT[] = []
  let nextLocal = ctx.argCount
  const allocLocal = (ty: ValTypeT): number => {
    const id = nextLocal++
    locals.push(ty)
    return id
  }

  const tickLocal = allocLocal(ValType.i32)
  const tmpI32 = allocLocal(ValType.i32)
  const tmpF64 = allocLocal(ValType.f64)
  const tmpF64B = allocLocal(ValType.f64)
  const tmpI64 = allocLocal(ValType.i64)

  const varLocals = new Map<number, { local: number; isI32: boolean }>()
  for (const vid of analysis.usedVars) {
    const isI32 = analysis.i32Vars.has(vid)
    varLocals.set(vid, { local: allocLocal(isI32 ? ValType.i32 : ValType.f64), isI32 })
  }

  type LoweredKind = 'i32' | 'f64' | 'bool'
  const valLocals = new Map<number, { local: number; kind: LoweredKind }>()

  const getValAsI32 = (id: number): number[] => {
    const info = valLocals.get(id)
    if (!info) throw new Error(`missing SSA value ${id}`)
    if (info.kind === 'i32' || info.kind === 'bool') return Instr.localGet(info.local)
    return [...Instr.localGet(info.local), ...Instr.i32TruncF64S()]
  }

  const getValAsF64 = (id: number): number[] => {
    const info = valLocals.get(id)
    if (!info) throw new Error(`missing SSA value ${id}`)
    if (info.kind === 'f64') return Instr.localGet(info.local)
    return [...Instr.localGet(info.local), ...Instr.f64ConvertI32S()]
  }

  /** Inline NaN-boxed i64 Val -> f64 load (fast path for numeric bits, fallback valToNumber). */
  const emitUnboxValI64ToF64 = (): number[] => [
    ...Instr.localTee(tmpI64),
    ...Instr.i64Const(48n),
    ...Instr.i64ShrU(),
    ...Instr.i32WrapI64(),
    ...Instr.i32Const(0xfff8),
    ...Instr.i32And(),
    ...Instr.i32Const(0x7ff8),
    ...Instr.i32Ne(),
    ...Instr.if(ValType.f64),
    ...Instr.localGet(tmpI64),
    ...Instr.f64ReinterpretI64(),
    ...Instr.else(),
    ...Instr.localGet(tmpI64),
    ...Instr.call(ctx.valToNumberFuncIdx),
    ...Instr.end(),
  ]

  const emitWatchdog = (): number[] => {
    if (!ctx.isWarp) return []
    return [
      ...Instr.localGet(tickLocal),
      ...Instr.i32Const(1),
      ...Instr.i32Add(),
      ...Instr.localTee(tickLocal),
      ...Instr.i32Const(65535),
      ...Instr.i32And(),
      ...Instr.i32Eqz(),
      ...Instr.if(),
      ...Instr.i32Const(0),
      ...Instr.call(ctx.warpTickImportIdx),
      ...Instr.end(),
    ]
  }

  const emitRegion = (region: MirRegion, out: number[]): boolean => {
    for (const node of region.ops) {
      const kind = node.op.op
      const data = node.op.data as any
      const resId = node.results?.[0]?.id
      const resRange = resId !== undefined ? analysis.valRanges.get(resId) : undefined
      const resIsI32 = fitsI32(resRange)

      switch (kind) {
        case 'const_f64':
        case 'const_i64': {
          if (resId === undefined) break
          const n = Number(data)
          if (resIsI32) {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(...Instr.i32Const(n | 0), ...Instr.localSet(loc))
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(...Instr.f64Const(n), ...Instr.localSet(loc))
          }
          break
        }
        case 'const_bool': {
          if (resId === undefined) break
          const loc = allocLocal(ValType.i32)
          valLocals.set(resId, { local: loc, kind: 'bool' })
          out.push(...Instr.i32Const(data ? 1 : 0), ...Instr.localSet(loc))
          break
        }
        case 'var_get_f64':
        case 'var_get': {
          if (resId === undefined) break
          const v = varLocals.get(Number(data))!
          if (v.isI32) {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(...Instr.localGet(v.local), ...Instr.localSet(loc))
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(...Instr.localGet(v.local), ...Instr.localSet(loc))
          }
          break
        }
        case 'var_set_f64':
        case 'var_set': {
          const v = varLocals.get(Number(data.var))!
          const valId = Number(data.value)
          if (v.isI32) {
            out.push(...getValAsI32(valId), ...Instr.localSet(v.local))
          } else {
            out.push(...getValAsF64(valId), ...Instr.localSet(v.local))
          }
          break
        }
        case 'f64_add':
        case 'sc_add': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          if (resIsI32 && valLocals.get(a)?.kind === 'i32' && valLocals.get(b)?.kind === 'i32') {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(
              ...getValAsI32(a),
              ...getValAsI32(b),
              ...Instr.i32Add(),
              ...Instr.localSet(loc),
            )
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(
              ...getValAsF64(a),
              ...getValAsF64(b),
              ...Instr.f64Add(),
              ...Instr.localSet(loc),
            )
          }
          break
        }
        case 'f64_sub':
        case 'sc_sub': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          if (resIsI32 && valLocals.get(a)?.kind === 'i32' && valLocals.get(b)?.kind === 'i32') {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(
              ...getValAsI32(a),
              ...getValAsI32(b),
              ...Instr.i32Sub(),
              ...Instr.localSet(loc),
            )
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(
              ...getValAsF64(a),
              ...getValAsF64(b),
              ...Instr.f64Sub(),
              ...Instr.localSet(loc),
            )
          }
          break
        }
        case 'f64_mul':
        case 'sc_mul': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          if (resIsI32 && valLocals.get(a)?.kind === 'i32' && valLocals.get(b)?.kind === 'i32') {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(
              ...getValAsI32(a),
              ...getValAsI32(b),
              ...Instr.i32Mul(),
              ...Instr.localSet(loc),
            )
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(
              ...getValAsF64(a),
              ...getValAsF64(b),
              ...Instr.f64Mul(),
              ...Instr.localSet(loc),
            )
          }
          break
        }
        case 'f64_div': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          const loc = allocLocal(ValType.f64)
          valLocals.set(resId, { local: loc, kind: 'f64' })
          out.push(...getValAsF64(a), ...getValAsF64(b), ...Instr.f64Div(), ...Instr.localSet(loc))
          break
        }
        case 'sc_mod': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          const ar = analysis.valRanges.get(a)
          const br = analysis.valRanges.get(b)
          const bConst = analysis.constValues.get(b)

          if (
            resIsI32 &&
            ar &&
            ar.lo >= 0 &&
            bConst !== undefined &&
            Number.isInteger(bConst) &&
            bConst >= 1 &&
            bConst <= I32_MAX
          ) {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            if (bConst === 1) {
              out.push(...Instr.i32Const(0), ...Instr.localSet(loc))
            } else if ((bConst & (bConst - 1)) === 0) {
              out.push(
                ...getValAsI32(a),
                ...Instr.i32Const(bConst - 1),
                ...Instr.i32And(),
                ...Instr.localSet(loc),
              )
            } else if (ar.hi < 2 * bConst) {
              out.push(
                ...getValAsI32(a),
                ...Instr.localTee(tmpI32),
                ...Instr.i32Const(bConst),
                ...Instr.i32GeU(),
                ...Instr.if(ValType.i32),
                ...Instr.localGet(tmpI32),
                ...Instr.i32Const(bConst),
                ...Instr.i32Sub(),
                ...Instr.else(),
                ...Instr.localGet(tmpI32),
                ...Instr.end(),
                ...Instr.localSet(loc),
              )
            } else {
              const magic = computeMagicDivU32(bConst, ar.hi)
              if (magic) {
                out.push(
                  ...getValAsI32(a),
                  ...Instr.localTee(tmpI32),
                  ...Instr.localGet(tmpI32),
                  ...Instr.i64ExtendI32U(),
                  ...Instr.i64Const(magic.magic),
                  ...Instr.i64Mul(),
                  ...Instr.i64Const(BigInt(magic.shift)),
                  ...Instr.i64ShrU(),
                  ...Instr.i32WrapI64(),
                  ...Instr.i32Const(bConst),
                  ...Instr.i32Mul(),
                  ...Instr.i32Sub(),
                  ...Instr.localSet(loc),
                )
              } else {
                out.push(
                  ...getValAsI32(a),
                  ...Instr.i32Const(bConst),
                  ...Instr.i32RemU(),
                  ...Instr.localSet(loc),
                )
              }
            }
          } else if (resIsI32 && ar && br && ar.lo >= 0 && br.lo >= 1) {
            const loc = allocLocal(ValType.i32)
            valLocals.set(resId, { local: loc, kind: 'i32' })
            out.push(
              ...getValAsI32(a),
              ...getValAsI32(b),
              ...Instr.i32RemU(),
              ...Instr.localSet(loc),
            )
          } else {
            const loc = allocLocal(ValType.f64)
            valLocals.set(resId, { local: loc, kind: 'f64' })
            out.push(
              ...getValAsF64(a),
              ...Instr.localSet(tmpF64),
              ...getValAsF64(b),
              ...Instr.localSet(tmpF64B),
              ...Instr.localGet(tmpF64B),
              ...Instr.f64Const(0),
              ...Instr.f64Eq(),
              ...Instr.if(ValType.f64),
              ...Instr.f64Const(Number.NaN),
              ...Instr.else(),
              ...Instr.localGet(tmpF64),
              ...Instr.localGet(tmpF64),
              ...Instr.localGet(tmpF64B),
              ...Instr.f64Div(),
              ...Instr.f64Floor(),
              ...Instr.localGet(tmpF64B),
              ...Instr.f64Mul(),
              ...Instr.f64Sub(),
              ...Instr.end(),
              ...Instr.localSet(loc),
            )
          }
          break
        }
        case 'f64_eq':
        case 'sc_eq':
        case 'f64_lt':
        case 'f64_gt':
        case 'f64_le':
        case 'f64_ge': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          const loc = allocLocal(ValType.i32)
          valLocals.set(resId, { local: loc, kind: 'bool' })
          const bothI32 = valLocals.get(a)?.kind === 'i32' && valLocals.get(b)?.kind === 'i32'
          if (bothI32) {
            out.push(...getValAsI32(a), ...getValAsI32(b))
            if (kind === 'f64_eq' || kind === 'sc_eq') out.push(...Instr.i32Eq())
            else if (kind === 'f64_lt') out.push(...Instr.i32LtS())
            else if (kind === 'f64_gt') out.push(...Instr.i32GtS())
            else if (kind === 'f64_le') out.push(...Instr.i32LeS())
            else out.push(...Instr.i32GeS())
          } else {
            out.push(...getValAsF64(a), ...getValAsF64(b))
            if (kind === 'f64_eq' || kind === 'sc_eq') out.push(...Instr.f64Eq())
            else if (kind === 'f64_lt') out.push(...Instr.f64Lt())
            else if (kind === 'f64_gt') out.push(...Instr.f64Gt())
            else if (kind === 'f64_le') out.push(...Instr.f64Le())
            else out.push(...Instr.f64Ge())
          }
          out.push(...Instr.localSet(loc))
          break
        }
        case 'bool_or': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          const loc = allocLocal(ValType.i32)
          valLocals.set(resId, { local: loc, kind: 'bool' })
          out.push(...getValAsI32(a), ...getValAsI32(b), ...Instr.i32Or(), ...Instr.localSet(loc))
          break
        }
        case 'bool_and': {
          if (resId === undefined) break
          const [a, b] = data as [number, number]
          const loc = allocLocal(ValType.i32)
          valLocals.set(resId, { local: loc, kind: 'bool' })
          out.push(...getValAsI32(a), ...getValAsI32(b), ...Instr.i32And(), ...Instr.localSet(loc))
          break
        }
        case 'bool_not': {
          if (resId === undefined) break
          const loc = allocLocal(ValType.i32)
          valLocals.set(resId, { local: loc, kind: 'bool' })
          out.push(...getValAsI32(Number(data)), ...Instr.i32Eqz(), ...Instr.localSet(loc))
          break
        }
        case 'list_delete_all': {
          const ref = listMap.get(Number(data.list))!
          const hdr = ctx.listHeaderBase + ref.slot * 16
          out.push(...Instr.i32Const(hdr), ...Instr.i32Const(0), ...Instr.i32Store(4))
          break
        }
        case 'list_push': {
          const ref = listMap.get(Number(data.list))!
          const hdr = ctx.listHeaderBase + ref.slot * 16
          const valId = Number(data.value)
          const valInfo = valLocals.get(valId)
          if (valInfo?.kind === 'i32' || valInfo?.kind === 'bool') {
            out.push(...getValAsF64(valId), ...Instr.i64ReinterpretF64())
          } else {
            out.push(...getValAsF64(valId), ...Instr.call(ctx.numCanonicalFuncIdx))
          }
          out.push(
            ...Instr.localSet(tmpI64),
            ...Instr.i32Const(hdr),
            ...Instr.i32Load(4),
            ...Instr.localTee(tmpI32),
            ...Instr.i32Const(hdr),
            ...Instr.i32Load(8),
            ...Instr.i32Eq(),
            ...Instr.if(),
            ...Instr.i32Const(hdr),
            ...Instr.localGet(tmpI64),
            ...Instr.call(ctx.listAddFuncIdx),
            ...Instr.else(),
            ...Instr.i32Const(hdr),
            ...Instr.i32Load(0),
            ...Instr.localGet(tmpI32),
            ...Instr.i32Const(3),
            ...Instr.i32Shl(),
            ...Instr.i32Add(),
            ...Instr.localGet(tmpI64),
            ...Instr.i64Store(0),
            ...Instr.i32Const(hdr),
            ...Instr.localGet(tmpI32),
            ...Instr.i32Const(1),
            ...Instr.i32Add(),
            ...Instr.i32Store(4),
            ...Instr.end(),
          )
          break
        }
        case 'list_get': {
          if (resId === undefined) break
          const ref = listMap.get(Number(data.list))!
          const hdr = ctx.listHeaderBase + ref.slot * 16
          const idxId = Number(data.index)
          const loc = allocLocal(ValType.f64)
          valLocals.set(resId, { local: loc, kind: 'f64' })
          const loadElem = ref.numericOnly
            ? Instr.f64Load(0)
            : [...Instr.i64Load(0), ...emitUnboxValI64ToF64()]
          if (valLocals.get(idxId)?.kind === 'i32') {
            out.push(
              ...getValAsI32(idxId),
              ...Instr.i32Const(1),
              ...Instr.i32Sub(),
              ...Instr.localTee(tmpI32),
              ...Instr.i32Const(hdr),
              ...Instr.i32Load(4),
              ...Instr.i32LtU(),
              ...Instr.if(ValType.f64),
              ...Instr.i32Const(hdr),
              ...Instr.i32Load(0),
              ...Instr.localGet(tmpI32),
              ...Instr.i32Const(3),
              ...Instr.i32Shl(),
              ...Instr.i32Add(),
              ...loadElem,
              ...Instr.else(),
              ...Instr.f64Const(0),
              ...Instr.end(),
              ...Instr.localSet(loc),
            )
          } else {
            out.push(
              ...getValAsF64(idxId),
              ...Instr.localTee(tmpF64),
              ...Instr.f64Const(1),
              ...Instr.f64Ge(),
              ...Instr.localGet(tmpF64),
              ...Instr.i32Const(hdr),
              ...Instr.i32Load(4),
              ...Instr.f64ConvertI32S(),
              ...Instr.f64Const(1),
              ...Instr.f64Add(),
              ...Instr.f64Lt(),
              ...Instr.i32And(),
              ...Instr.if(ValType.f64),
              ...Instr.i32Const(hdr),
              ...Instr.i32Load(0),
              ...Instr.localGet(tmpF64),
              ...Instr.i32TruncF64S(),
              ...Instr.i32Const(1),
              ...Instr.i32Sub(),
              ...Instr.i32Const(3),
              ...Instr.i32Shl(),
              ...Instr.i32Add(),
              ...loadElem,
              ...Instr.else(),
              ...Instr.f64Const(0),
              ...Instr.end(),
              ...Instr.localSet(loc),
            )
          }
          break
        }
        case 'ctrl_if': {
          const condId = Number(data.cond)
          out.push(...getValAsI32(condId), ...Instr.if())
          if (!emitRegion(data.then_region, out)) return false
          if (data.else_region && data.else_region.ops.length > 0) {
            out.push(...Instr.else())
            if (!emitRegion(data.else_region, out)) return false
          }
          out.push(...Instr.end())
          break
        }
        case 'ctrl_repeat': {
          const countId = Number(data.count)
          const remLocal = allocLocal(ValType.i32)
          const countInfo = valLocals.get(countId)
          if (countInfo?.kind === 'i32') {
            out.push(...getValAsI32(countId), ...Instr.localSet(remLocal))
          } else {
            // Trap-free Scratch repeat count conversion (NaN / <=0 -> 0, clamp to i32)
            out.push(
              ...getValAsF64(countId),
              ...Instr.localTee(tmpF64),
              ...Instr.f64Const(0.5),
              ...Instr.f64Ge(),
              ...Instr.localGet(tmpF64),
              ...Instr.f64Const(I32_MAX),
              ...Instr.f64Le(),
              ...Instr.i32And(),
              ...Instr.if(ValType.i32),
              ...Instr.localGet(tmpF64),
              ...Instr.f64Const(0.5),
              ...Instr.f64Add(),
              ...Instr.f64Floor(),
              ...Instr.i32TruncF64S(),
              ...Instr.else(),
              ...Instr.i32Const(0),
              ...Instr.end(),
              ...Instr.localSet(remLocal),
            )
          }
          out.push(
            ...Instr.block(),
            ...Instr.loop(),
            ...Instr.localGet(remLocal),
            ...Instr.i32Const(0),
            ...Instr.i32LeS(),
            ...Instr.br_if(1),
            ...Instr.localGet(remLocal),
            ...Instr.i32Const(1),
            ...Instr.i32Sub(),
            ...Instr.localSet(remLocal),
            ...emitWatchdog(),
          )
          if (!emitRegion(data.body, out)) return false
          out.push(...Instr.br(0), ...Instr.end(), ...Instr.end())
          break
        }
        case 'ctrl_while': {
          const condOps: MirOpNode[] = data.cond_region.ops
          const last = condOps[condOps.length - 1]
          if (!last || last.op.op !== 'ctrl_yield_values' || !Array.isArray(last.op.data)) {
            return false
          }
          const yieldValId = Number(last.op.data[0])
          out.push(...Instr.block(), ...Instr.loop())
          if (!emitRegion({ ops: condOps.slice(0, -1) }, out)) return false
          out.push(
            ...getValAsI32(yieldValId),
            ...Instr.i32Eqz(),
            ...Instr.br_if(1),
            ...emitWatchdog(),
          )
          if (!emitRegion(data.body_region, out)) return false
          out.push(...Instr.br(0), ...Instr.end(), ...Instr.end())
          break
        }
        case 'ctrl_yield_values':
          break
        default:
          return false
      }
    }
    return true
  }

  // Entry: load only variables that might be read before first write
  const body: number[] = []
  for (const vid of analysis.usedVars) {
    if (analysis.mustDefOnEntry.has(vid)) continue
    const ref = varMap.get(vid)!
    const vloc = varLocals.get(vid)!
    const addr = ctx.stageVarBase + ref.slot * 8
    body.push(...Instr.i32Const(addr), ...Instr.i64Load(), ...emitUnboxValI64ToF64())
    body.push(...Instr.localSet(vloc.local))
  }

  if (!emitRegion(mirProc.body, body)) return null

  // Exit: flush written variables back to linear memory (canonicalizing NaN for f64 locals)
  for (const vid of analysis.writtenVars) {
    const ref = varMap.get(vid)!
    const vloc = varLocals.get(vid)!
    const addr = ctx.stageVarBase + ref.slot * 8
    body.push(...Instr.i32Const(addr))
    if (vloc.isI32) {
      body.push(
        ...Instr.localGet(vloc.local),
        ...Instr.f64ConvertI32S(),
        ...Instr.i64ReinterpretF64(),
      )
    } else {
      body.push(...Instr.localGet(vloc.local), ...Instr.call(ctx.numCanonicalFuncIdx))
    }
    body.push(...Instr.i64Store())
  }

  return { locals, body }
}
