import { afterEach, expect, test } from 'bun:test'
import { createTurboWarpBackend } from '../src/lib/turbowarp-backend'
import type { TurboWarpScaffoldingNamespace } from '../src/lib/turbowarp-adapter'

const old = {
  canvas: globalThis.HTMLCanvasElement,
  window: globalThis.window,
  navigator: globalThis.navigator,
  raf: globalThis.requestAnimationFrame,
  cancel: globalThis.cancelAnimationFrame,
}
const calls: string[] = []
class Canvas {
  clientWidth = 480
  clientHeight = 360
}
class VM {
  static latest: VM
  constructor() {
    VM.latest = this
  }
  runtime: { targets: unknown[] } = { targets: [] }
  setCompatibilityMode() {}
  setLocale() {
    return Promise.resolve()
  }
  setStageSize() {}
  attachRenderer(r: Renderer) {
    calls.push('attach')
    expect(r.canvas).toBe(canvas)
  }
  attachStorage() {}
  start() {
    calls.push('start')
  }
  stopAll() {}
  clear() {
    calls.push('clear')
  }
  quit() {
    calls.push('quit')
  }
  setTurboMode() {}
  postIOData() {}
  greenFlag() {}
  on() {}
  removeListener() {}
  async loadProject() {
    calls.push('load')
  }
}
class Renderer {
  gl = { getExtension: () => ({ loseContext: () => calls.push('lose') }) }
  constructor(public canvas: HTMLCanvasElement) {
    calls.push('renderer')
  }
  draw() {
    calls.push('draw')
  }
  resize() {}
  pick(_x: number, _y: number, _w: number, _h: number, candidates: number[]) {
    calls.push(`pick:${candidates.join(',')}`)
    return candidates[0] ?? -1
  }
  getBounds() {
    return null
  }
  getFencedPositionOfDrawable(id: number, p: [number, number]) {
    calls.push(`fence:${id}`)
    return p
  }
}
const namespace = {
  VM,
  Renderer,
  Storage: class {},
  AudioEngine: class {},
} as unknown as TurboWarpScaffoldingNamespace
let canvas: HTMLCanvasElement
function setup() {
  calls.length = 0
  globalThis.HTMLCanvasElement = Canvas as unknown as typeof HTMLCanvasElement
  Object.defineProperty(globalThis, 'window', { configurable: true, value: {} })
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { language: 'en' } })
  globalThis.requestAnimationFrame = () => 1
  globalThis.cancelAnimationFrame = () => {}
  canvas = new Canvas() as unknown as HTMLCanvasElement
}
afterEach(() => {
  globalThis.HTMLCanvasElement = old.canvas
  Object.defineProperty(globalThis, 'window', { configurable: true, value: old.window })
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: old.navigator })
  globalThis.requestAnimationFrame = old.raf
  globalThis.cancelAnimationFrame = old.cancel
})
test('creates one shared renderer lazily and releases ownership once', async () => {
  setup()
  const backend = createTurboWarpBackend(namespace)
  expect(calls).toEqual([])
  backend.renderer.attachCanvas(canvas)
  backend.renderer.attachCanvas(canvas)
  backend.renderer.requestDraw(backend.vm.snapshot())
  expect(calls.filter((x) => x === 'renderer')).toHaveLength(1)
  expect(calls).toContain('attach')
  expect(calls).toContain('draw')
  await Promise.all([backend.dispose!(), backend.dispose!()])
  expect(calls.filter((x) => x === 'quit')).toHaveLength(1)
  expect(calls.filter((x) => x === 'lose')).toHaveLength(1)
})
test('syncs the initial project and coalesces edits', async () => {
  setup()
  const backend = createTurboWarpBackend(namespace)
  const synced = () =>
    new Promise<void>((resolve) => {
      const off = backend.vm.on('TURBOWARP_PROJECT_SYNCED', () => {
        off()
        resolve()
      })
    })
  const initial = synced()
  backend.renderer.attachCanvas(canvas)
  await initial
  expect(calls.filter((x) => x === 'load')).toHaveLength(1)
  const edited = synced()
  backend.vm.emit('PROJECT_CHANGED', {})
  backend.vm.emit('PROJECT_CHANGED', {})
  await edited
  expect(calls.filter((x) => x === 'load')).toHaveLength(2)
  await backend.dispose!()
})
test('maps picked and fenced originals to editor IDs and retains clone IDs', async () => {
  setup()
  const backend = createTurboWarpBackend(namespace)
  const original = backend.vm.snapshot().project.targets.find((t) => !t.isStage)!
  const sprite = { name: original.name, costumes: [], sounds: [] }
  VM.latest.runtime.targets.push(
    {
      id: 'tw-original',
      isOriginal: true,
      isStage: false,
      sprite,
      drawableID: 42,
      variables: {},
      blocks: { _blocks: {} },
    },
    {
      id: 'tw-clone',
      isOriginal: false,
      isStage: false,
      sprite,
      drawableID: 43,
      variables: {},
      blocks: { _blocks: {} },
    },
    {
      id: 'unknown',
      isOriginal: true,
      isStage: false,
      sprite: { ...sprite, name: 'unknown' },
      drawableID: 44,
      variables: {},
      blocks: { _blocks: {} },
    },
  )
  const synced = new Promise<void>((resolve) => {
    const off = backend.vm.on('TURBOWARP_PROJECT_SYNCED', () => {
      off()
      resolve()
    })
  })
  backend.renderer.attachCanvas(canvas)
  expect(backend.renderer.pick(0, 0)).toBeNull()
  await synced
  expect(backend.renderer.pick(0, 0, 1, 1, [original.id!])).toBe(original.id!)
  expect(backend.renderer.pick(0, 0, 1, 1, ['tw-clone'])).toBe('tw-clone')
  expect(backend.renderer.pick(0, 0, 1, 1, ['unknown'])).toBeNull()
  expect(backend.renderer.getFencedPositionOfDrawable(original.id!, [1, 2])).toEqual([1, 2])
  expect(calls).toContain('fence:42')
  expect(backend.renderer.getFencedPositionOfDrawable('tw-clone', [3, 4])).toEqual([3, 4])
  expect(calls).toContain('fence:43')
  expect(backend.renderer.getFencedPositionOfDrawable('unknown', [0, 0])).toEqual([0, 0])
  await backend.dispose!()
})
test('disposes an unattached VM, including when constructor validation fails', async () => {
  setup()
  const backend = createTurboWarpBackend({
    ...namespace,
    Renderer: undefined,
  } as unknown as TurboWarpScaffoldingNamespace)
  expect(() => backend.renderer.attachCanvas(canvas)).toThrow('Renderer')
  await backend.dispose!()
  expect(calls.filter((x) => x === 'quit')).toHaveLength(1)
})
test('skips full project reload on workspace-only block edits', async () => {
  setup()
  const backend = createTurboWarpBackend(namespace)
  const synced = new Promise<void>((resolve) => {
    const off = backend.vm.on('TURBOWARP_PROJECT_SYNCED', () => {
      off()
      resolve()
    })
  })
  backend.renderer.attachCanvas(canvas)
  await synced
  expect(calls.filter((x) => x === 'load')).toHaveLength(1)
  const target = backend.vm.snapshot().project.targets.find((t) => !t.isStage)!
  backend.vm.applyWorkspaceChange(target.id ?? target.name, { blocks: {} })
  await Promise.resolve()
  await Promise.resolve()
  expect(calls.filter((x) => x === 'load')).toHaveLength(1)
  await backend.dispose!()
})
test('skips idle RUNTIME_STEP snapshots and throttles active-frame snapshots during rapid RAF ticks', async () => {
  setup()
  const rafQueue: FrameRequestCallback[] = []
  globalThis.requestAnimationFrame = (cb: FrameRequestCallback) => {
    rafQueue.push(cb)
    return rafQueue.length
  }
  const backend = createTurboWarpBackend(namespace)
  let steps = 0
  backend.vm.on('RUNTIME_STEP', () => {
    steps += 1
  })
  const synced = new Promise<void>((resolve) => {
    const off = backend.vm.on('TURBOWARP_PROJECT_SYNCED', () => {
      off()
      resolve()
    })
  })
  backend.renderer.attachCanvas(canvas)
  await synced

  // Idle ticks must not emit RUNTIME_STEP snapshots.
  const idleTicks = rafQueue.splice(0)
  for (const tick of idleTicks) tick(16)
  expect(steps).toBe(0)

  // Spy on VM target cloning inside turboWarpSnapshot by tracking blocks getter access when active.
  let blockClones = 0
  const stage = backend.vm.snapshot().project.targets.find((t) => t.isStage)!
  const runtime = VM.latest.runtime as { targets: unknown[]; threads?: unknown[] }
  const blocksObj = {
    get _blocks() {
      blockClones += 1
      return {}
    },
  }
  runtime.targets.push({
    id: 'tw-stage',
    isOriginal: true,
    isStage: true,
    sprite: { name: stage.name, costumes: [], sounds: [] },
    variables: {},
    blocks: blocksObj,
  })
  runtime.threads = [{ updateMonitor: false, isKilled: false, status: 0, target: { sprite: { name: stage.name } }, topBlock: 'hat' }]

  for (let i = 0; i < 5; i += 1) {
    const next = rafQueue.splice(0)
    for (const tick of next) tick(16 * (i + 2))
  }
  expect(steps).toBe(5)
  expect(blockClones).toBe(1)

  // Returning to idle emits one settling step and stops snapshotting thereafter.
  runtime.threads = []
  const settle = rafQueue.splice(0)
  for (const tick of settle) tick(120)
  expect(steps).toBe(6)
  const afterIdle = rafQueue.splice(0)
  for (const tick of afterIdle) tick(136)
  expect(steps).toBe(6)

  await backend.dispose!()
})
test('defers block sync on workspace edits until greenFlag or block click', async () => {
  setup()
  const backend = createTurboWarpBackend(namespace)
  const nextSynced = () =>
    new Promise<void>((resolve) => {
      const off = backend.vm.on('TURBOWARP_PROJECT_SYNCED', () => {
        off()
        resolve()
      })
    })
  const initial = nextSynced()
  backend.renderer.attachCanvas(canvas)
  await initial

  const stage = backend.vm.snapshot().project.targets.find((t) => t.isStage)!
  const sprite = backend.vm.snapshot().project.targets.find((t) => !t.isStage)!
  let deleted = 0
  let created = 0
  let toggled: string | undefined
  const makeBlocks = () => {
    const map: Record<string, unknown> = {}
    return {
      _blocks: map,
      deleteAllBlocks() {
        deleted += 1
        for (const k of Object.keys(map)) delete map[k]
      },
      createBlock(b: Record<string, unknown>) {
        created += 1
        map[String(b.id)] = b
      },
      getBlock(id: string) {
        return map[id]
      },
      resetCache() {},
    }
  }
  const runtime = VM.latest.runtime as Record<string, unknown>
  runtime.targets = [
    { id: 'tw-stage', isOriginal: true, isStage: true, sprite: { name: stage.name, costumes: [], sounds: [] }, variables: {}, blocks: makeBlocks() },
    { id: 'tw-sprite', isOriginal: true, isStage: false, sprite: { name: sprite.name, costumes: [], sounds: [] }, variables: {}, blocks: makeBlocks() },
  ]
  runtime.setEditingTarget = () => {}
  runtime.on = () => {}
  runtime.removeListener = () => {}
  runtime.toggleScript = (id: string) => {
    toggled = id
  }

  // Editing blocks should NOT sync to TurboWarp VM immediately.
  backend.vm.applyWorkspaceChange(sprite.id ?? sprite.name, {
    blocks: {
      b1: { opcode: 'motion_movesteps', next: null, parent: null, inputs: {}, fields: {}, topLevel: true },
    },
  })
  await Promise.resolve()
  expect(deleted).toBe(0)
  expect(created).toBe(0)
  expect(calls.filter((x) => x === 'load')).toHaveLength(1)

  // Clicking a block syncs dirty blocks in-place on demand before executing.
  backend.vm.toggleScript('b1', sprite.id ?? sprite.name)
  expect(deleted).toBe(2)
  expect(created).toBe(1)
  expect(toggled).toBe('b1')

  // Editing again and pressing greenFlag syncs via loadProject.
  backend.vm.applyWorkspaceChange(sprite.id ?? sprite.name, {
    blocks: {
      b2: { opcode: 'motion_movesteps', next: null, parent: null, inputs: {}, fields: {}, topLevel: true },
    },
  })
  expect(deleted).toBe(2)
  const flagSynced = nextSynced()
  backend.vm.greenFlag()
  await flagSynced
  expect(calls.filter((x) => x === 'load')).toHaveLength(2)

  await backend.dispose!()
})
