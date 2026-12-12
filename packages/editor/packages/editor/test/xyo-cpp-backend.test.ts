import { describe, expect, test } from 'bun:test'
import { createXyoCppBackendFromModule, type XyoCppBrowserModule } from '../src/lib/xyo-cpp-backend'

function createFakeModule() {
  const heap = new Uint8Array(65536)
  let nextAlloc = 1024
  let snapshotText = JSON.stringify({ targets: [], running: false })
  const calls: string[] = []
  const encoder = new TextEncoder()

  const writeString = (text: string): number => {
    const bytes = encoder.encode(`${text}\0`)
    const ptr = nextAlloc
    nextAlloc += bytes.length
    heap.set(bytes, ptr)
    return ptr
  }

  const module: XyoCppBrowserModule = {
    HEAPU8: heap,
    _malloc(length) {
      const ptr = nextAlloc
      nextAlloc += Math.max(length, 1)
      return ptr
    },
    _free() {},
    _xyo_browser_create() {
      calls.push('create')
      return 1
    },
    _xyo_browser_destroy(handle) {
      calls.push(`destroy:${handle}`)
      return 1
    },
    _xyo_browser_load_sb3(_handle, _ptr, length) {
      calls.push(`load:${length > 0}`)
      return 1
    },
    _xyo_browser_green_flag() {
      calls.push('green_flag')
      snapshotText = JSON.stringify({
        running: true,
        targets: [{ name: 'Sprite1', isStage: false, x: 42, y: -10, direction: 180 }],
      })
      return 1
    },
    _xyo_browser_step() {
      calls.push('step')
      snapshotText = JSON.stringify({
        running: true,
        targets: [{ name: 'Sprite1', isStage: false, x: 52, y: -10, direction: 180 }],
      })
      return 1
    },
    _xyo_browser_stop() {
      calls.push('stop')
      snapshotText = JSON.stringify({ running: false, targets: [] })
      return 1
    },
    _xyo_browser_key(_handle, _key, down) {
      calls.push(`key:${down}`)
      return 1
    },
    _xyo_browser_mouse(_handle, x, y, down) {
      calls.push(`mouse:${x},${y},${down}`)
      return 1
    },
    _xyo_browser_wheel(_handle, dx, dy) {
      calls.push(`wheel:${dx},${dy}`)
      return 1
    },
    _xyo_browser_answer() {
      calls.push('answer')
      return 1
    },
    _xyo_browser_snapshot() {
      return writeString(snapshotText)
    },
    _xyo_browser_error() {
      return writeString('')
    },
  }

  return { module, calls }
}

describe('xyo-cpp WASM backend integration', () => {
  test('loads SB3, runs greenFlag/step, syncs snapshot to VM, forwards input, and disposes', async () => {
    const { module, calls } = createFakeModule()
    const backend = createXyoCppBackendFromModule(module)

    await backend.vm.loadProject({
      targets: [
        {
          isStage: true,
          name: 'Stage',
          variables: {},
          lists: {},
          broadcasts: {},
          blocks: {},
          comments: {},
          currentCostume: 0,
          costumes: [],
          sounds: [],
          volume: 100,
          layerOrder: 0,
        },
        {
          isStage: false,
          name: 'Sprite1',
          variables: {},
          lists: {},
          broadcasts: {},
          blocks: {},
          comments: {},
          currentCostume: 0,
          costumes: [],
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
        },
      ],
      monitors: [],
      extensions: [],
      meta: { semver: '3.0.0', vm: '0.2.0', agent: '' },
    })

    backend.vm.greenFlag()
    await new Promise((r) => setTimeout(r, 20))
    expect(backend.vm.isRunning()).toBe(true)
    const sprite = backend.vm.runtime.targets.find((t) => !t.isStage && t.name === 'Sprite1')
    expect(sprite?.x).toBe(42)
    expect(sprite?.y).toBe(-10)
    expect(sprite?.direction).toBe(180)

    backend.vm.step()
    expect(sprite?.x).toBe(52)

    backend.vm.postIOData('keyboard', { key: 'space', isDown: true })
    backend.vm.postIOData('mouse', { x: 10, y: 20, isDown: true, button: 0 })
    backend.vm.stopAll()
    await backend.dispose?.()

    expect(calls).toEqual([
      'create',
      'load:true',
      'load:true',
      'green_flag',
      'step',
      'key:1',
      'mouse:10,20,1',
      'stop',
      'destroy:1',
    ])
  })
})
