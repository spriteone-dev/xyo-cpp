import { ScratchCanvasRenderer, ScratchVM } from '@hikkaku/vm'
import type { RuntimeBackend } from './runtime-backends'

/**
 * Emscripten C ABI exported by pnsk-lab/xyo-cpp (`web/llvm-jit/native/browser_runtime.cpp`).
 */
export interface XyoCppBrowserModule {
  HEAPU8: Uint8Array
  _malloc(length: number): number
  _free(pointer: number): void
  _xyo_browser_create(): number
  _xyo_browser_destroy(handle: number): number
  _xyo_browser_load_sb3(handle: number, ptr: number, length: number): number
  _xyo_browser_green_flag(handle: number): number
  _xyo_browser_step(handle: number): number
  _xyo_browser_stop(handle: number): number
  _xyo_browser_key(handle: number, key: number, down: number): number
  _xyo_browser_mouse(
    handle: number,
    x: number,
    y: number,
    down: number,
    button: number,
    hasDown: number,
  ): number
  _xyo_browser_wheel(handle: number, dx: number, dy: number): number
  _xyo_browser_answer(handle: number, text: number): number
  _xyo_browser_snapshot(handle: number): number
  _xyo_browser_error(handle: number): number
}

export interface XyoCppBackendUrls {
  /** ES module factory emitted by pnsk-lab/xyo-cpp (`xyo_browser_unified.mjs`). */
  module: string
  /** Its Wasm binary (`xyo_browser_unified.wasm`). */
  wasm: string
}

type XyoSnapshotTarget = {
  name?: string
  isStage?: boolean
  x?: number
  y?: number
  direction?: number
  size?: number
  visible?: boolean
  currentCostume?: number
  variables?: Record<string, string | number | boolean | { value?: unknown }>
}

type XyoSnapshotPayload = {
  targets?: XyoSnapshotTarget[]
  running?: boolean
}

const encoder = new TextEncoder()
const decoder = new TextDecoder()

async function loadModuleFactory(url: string): Promise<unknown> {
  try {
    const source = await (await fetch(url)).text()
    const objectUrl = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }))
    try {
      return (await import(/* @vite-ignore */ objectUrl)).default
    } finally {
      URL.revokeObjectURL(objectUrl)
    }
  } catch {
    return (await import(/* @vite-ignore */ url)).default
  }
}

export function createXyoCppBackendFromModule(module: XyoCppBrowserModule): RuntimeBackend {
  const vm = new ScratchVM()
  const renderer = new ScratchCanvasRenderer()
  const handle = module._xyo_browser_create()
  if (!handle) throw new Error('xyo-cpp: _xyo_browser_create failed')

  let disposed = false
  let loaded = false
  let running = false
  let runGeneration = 0

  const withBytes = <T>(bytes: Uint8Array, fn: (ptr: number) => T): T => {
    const ptr = module._malloc(Math.max(bytes.length, 1))
    if (!ptr) throw new Error('xyo-cpp: WASM allocation failed')
    try {
      module.HEAPU8.set(bytes, ptr)
      return fn(ptr)
    } finally {
      module._free(ptr)
    }
  }

  const withCString = <T>(value: string, fn: (ptr: number) => T): T =>
    withBytes(encoder.encode(`${value}\0`), fn)

  const readCString = (ptr: number): string => {
    if (!ptr) return ''
    const bytes = module.HEAPU8
    let end = ptr
    while (end < bytes.length && bytes[end] !== 0) end++
    return decoder.decode(bytes.subarray(ptr, end))
  }

  const lastError = (): string => readCString(module._xyo_browser_error(handle)) || 'xyo-cpp runtime error'

  const syncSb3ToWasm = async (): Promise<void> => {
    const sb3 = await vm.saveProjectSb3()
    if (disposed) return
    const ok = withBytes(sb3, (ptr) => module._xyo_browser_load_sb3(handle, ptr, sb3.length))
    if (ok !== 1) throw new Error(`xyo-cpp load failed: ${lastError()}`)
    loaded = true
  }

  const applySnapshot = () => {
    if (disposed || !loaded) return
    const raw = readCString(module._xyo_browser_snapshot(handle))
    if (!raw) return
    let parsed: XyoSnapshotPayload
    try {
      parsed = JSON.parse(raw) as XyoSnapshotPayload
    } catch {
      return
    }
    if (typeof parsed.running === 'boolean') running = parsed.running
    if (!Array.isArray(parsed.targets)) return

    for (const remote of parsed.targets) {
      const target = vm.runtime.targets.find((t) =>
        remote.isStage ? t.isStage : !t.isStage && t.name === remote.name,
      )
      if (!target) continue
      if (typeof remote.x === 'number' && typeof remote.y === 'number') {
        target.x = remote.x
        target.y = remote.y
      }
      if (typeof remote.direction === 'number') target.direction = remote.direction
      if (typeof remote.size === 'number') target.size = remote.size
      if (typeof remote.visible === 'boolean') target.visible = remote.visible
      if (typeof remote.currentCostume === 'number') target.currentCostume = remote.currentCostume
      if (remote.variables && typeof remote.variables === 'object') {
        for (const [varId, entry] of Object.entries(remote.variables)) {
          const localVar = target.variables[varId]
          if (!Array.isArray(localVar)) continue
          if (entry && typeof entry === 'object' && 'value' in entry) {
            localVar[1] = entry.value as string | number | boolean
          } else if (typeof entry === 'string' || typeof entry === 'number' || typeof entry === 'boolean') {
            localVar[1] = entry
          }
        }
      }
    }
    const snapshot = vm.snapshot()
    renderer.requestDraw(snapshot)
    vm.emit('TARGETS_UPDATE', snapshot)
  }

  const origLoadProject = vm.loadProject.bind(vm)
  const origStopAll = vm.stopAll.bind(vm)
  const origPostIOData = vm.postIOData.bind(vm)

  vm.isRunning = () => running

  vm.loadProject = async (input) => {
    const project = await origLoadProject(input)
    if (disposed) return project
    await syncSb3ToWasm()
    applySnapshot()
    return project
  }

  vm.greenFlag = () => {
    if (disposed) return
    const gen = ++runGeneration
    running = true
    vm.emit('PROJECT_RUN_START', vm.snapshot())
    void (async () => {
      try {
        await syncSb3ToWasm()
        if (disposed || gen !== runGeneration) return
        if (module._xyo_browser_green_flag(handle) !== 1) {
          throw new Error(`xyo-cpp greenFlag failed: ${lastError()}`)
        }
        applySnapshot()
      } catch (error) {
        if (gen === runGeneration) {
          running = false
          vm.emit('PROJECT_RUN_STOP', vm.snapshot())
        }
        console.error(error)
      }
    })()
  }

  vm.step = () => {
    if (disposed || !running || !loaded) return vm.snapshot()
    if (module._xyo_browser_step(handle) !== 1) {
      running = false
      vm.emit('PROJECT_RUN_STOP', vm.snapshot())
      throw new Error(`xyo-cpp step failed: ${lastError()}`)
    }
    applySnapshot()
    return vm.snapshot()
  }

  vm.stopAll = () => {
    runGeneration++
    running = false
    if (!disposed && loaded) {
      module._xyo_browser_stop(handle)
    }
    origStopAll()
  }

  vm.postIOData = (device, data) => {
    origPostIOData(device, data)
    if (disposed || !loaded || !data || typeof data !== 'object') return
    const payload = data as Record<string, unknown>
    if (device === 'keyboard' && typeof payload.key === 'string') {
      withCString(payload.key, (ptr) => module._xyo_browser_key(handle, ptr, payload.isDown ? 1 : 0))
    } else if (device === 'mouse') {
      const x = typeof payload.x === 'number' ? payload.x : 0
      const y = typeof payload.y === 'number' ? payload.y : 0
      const hasDown = typeof payload.isDown === 'boolean' ? 1 : 0
      const down = payload.isDown ? 1 : 0
      const button = typeof payload.button === 'number' ? payload.button : 0
      module._xyo_browser_mouse(handle, x, y, down, button, hasDown)
    } else if (device === 'wheel') {
      const dx = typeof payload.deltaX === 'number' ? payload.deltaX : 0
      const dy = typeof payload.deltaY === 'number' ? payload.deltaY : 0
      module._xyo_browser_wheel(handle, dx, dy)
    } else if (device === 'answer' && typeof payload.answer === 'string') {
      withCString(payload.answer, (ptr) => module._xyo_browser_answer(handle, ptr))
    }
  }

  return {
    vm,
    renderer,
    executionDriver: 'editor',
    dispose() {
      if (disposed) return
      disposed = true
      runGeneration++
      running = false
      module._xyo_browser_destroy(handle)
    },
  }
}

export async function createXyoCppBackend(urls: XyoCppBackendUrls): Promise<RuntimeBackend> {
  const factory = (await loadModuleFactory(urls.module)) as (options: {
    wasmBinary?: Uint8Array
    locateFile?: (path: string) => string
  }) => Promise<XyoCppBrowserModule>
  const wasmBinary = new Uint8Array(await (await fetch(urls.wasm)).arrayBuffer())
  const module = await factory({
    wasmBinary,
    locateFile: (path) => (path.endsWith('.wasm') ? urls.wasm : path),
  })
  return createXyoCppBackendFromModule(module)
}
