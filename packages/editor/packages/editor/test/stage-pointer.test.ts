import { afterEach, describe, expect, it } from 'bun:test'
import type { ScratchTarget } from '@hikkaku/vm'
import { createStagePointerController } from '../src/lib/stage-interactions'

type Listener = (event: unknown) => void

function createMockEnvironment() {
  const windowListeners = new Map<string, Set<Listener>>()
  const prevWindow = globalThis.window
  const mockWindow = {
    addEventListener(type: string, listener: Listener) {
      let set = windowListeners.get(type)
      if (!set) windowListeners.set(type, (set = new Set()))
      set.add(listener)
    },
    removeEventListener(type: string, listener: Listener) {
      windowListeners.get(type)?.delete(listener)
    },
    dispatch(type: string, event: unknown) {
      for (const listener of [...(windowListeners.get(type) ?? [])]) listener(event)
    },
  }
  Object.defineProperty(globalThis, 'window', { configurable: true, value: mockWindow })
  return {
    windowListeners,
    mockWindow,
    restore() {
      Object.defineProperty(globalThis, 'window', { configurable: true, value: prevWindow })
    },
  }
}

function createCanvas(width = 480, height = 360) {
  const captures = new Set<number>()
  return {
    captures,
    getBoundingClientRect: () => ({ left: 0, top: 0, width, height }),
    setPointerCapture: (id: number) => { captures.add(id) },
    hasPointerCapture: (id: number) => captures.has(id),
    releasePointerCapture: (id: number) => { captures.delete(id) },
  } as unknown as HTMLCanvasElement & { captures: Set<number> }
}

function pointerEvent(init: Partial<PointerEvent> = {}): PointerEvent {
  return {
    pointerId: 1,
    pointerType: 'mouse',
    button: 0,
    buttons: 1,
    clientX: 240,
    clientY: 180,
    preventDefault() {},
    ...init,
  } as PointerEvent
}

describe('createStagePointerController', () => {
  let restoreWindow: (() => void) | undefined

  afterEach(() => {
    restoreWindow?.()
    restoreWindow = undefined
  })

  it('forwards clicks cleanly without picking or dragging when running or tapping with buttons=0', () => {
    const env = createMockEnvironment()
    restoreWindow = env.restore
    const canvas = createCanvas(960, 720)
    const calls: string[] = []
    const mouseEvents: Record<string, unknown>[] = []
    const sprite: ScratchTarget = {
      id: 'sprite1',
      name: 'Sprite1',
      isStage: false,
      x: 0,
      y: 0,
      draggable: false,
    } as ScratchTarget

    let running = true
    const controller = createStagePointerController({
      getCanvas: () => canvas,
      getRenderer: () => ({
        pick: () => {
          calls.push('pick')
          return 'sprite1'
        },
        getFencedPositionOfDrawable: (_id, pos) => pos,
      }),
      getTarget: () => {
        calls.push('getTarget')
        return sprite
      },
      isRunning: () => running,
      allowSelectOnClick: true,
      dragStoppedSprites: true,
      postMouse: (data) => mouseEvents.push(data),
      selectTarget: (id) => calls.push(`select:${id}`),
      startDrag: (id) => calls.push(`startDrag:${id}`),
      stopDrag: (id) => calls.push(`stopDrag:${id}`),
      postSpriteInfo: (data) => calls.push(`info:${data.x},${data.y}`),
    })

    // Rapid tap/click with buttons=0 on pointerdown and slight jitter (>=4px) should not pick, select, or drag.
    controller.beginDrag(pointerEvent({ pointerId: 11, pointerType: 'touch', buttons: 0, clientX: 480, clientY: 360 }))
    controller.moveDrag(pointerEvent({ pointerId: 11, pointerType: 'touch', buttons: 0, clientX: 490, clientY: 365 }))
    controller.endDrag(pointerEvent({ pointerId: 11, pointerType: 'touch', buttons: 0, clientX: 490, clientY: 365 }))
    controller.pickSprite(pointerEvent({ clientX: 490, clientY: 365 }))

    expect(calls).toEqual(['pick', 'getTarget'])
    expect(mouseEvents.map((m) => ({ isDown: m.isDown, wasDragged: m.wasDragged, x: m.x, y: m.y, w: m.canvasWidth }))).toEqual([
      { isDown: true, wasDragged: undefined, x: 480, y: 360, w: 960 },
      { isDown: true, wasDragged: undefined, x: 490, y: 365, w: 960 },
      { isDown: false, wasDragged: false, x: 490, y: 365, w: 960 },
    ])

    // Second click right away: ZERO pick calls when not moved past drag threshold.
    calls.length = 0
    controller.beginDrag(pointerEvent({ pointerId: 12, clientX: 400, clientY: 300 }))
    controller.endDrag(pointerEvent({ pointerId: 12, buttons: 0, clientX: 401, clientY: 300 }))
    controller.pickSprite(pointerEvent({ clientX: 401, clientY: 300 }))
    expect(calls).toEqual([])

    running = false
    controller.dispose()
  })

  it('releases stuck mouse-down state via window pointerup if released outside canvas', () => {
    const env = createMockEnvironment()
    restoreWindow = env.restore
    const canvas = createCanvas(480, 360)
    const mouseEvents: Record<string, unknown>[] = []

    const controller = createStagePointerController({
      getCanvas: () => canvas,
      getRenderer: () => ({ pick: () => null, getFencedPositionOfDrawable: (_id, pos) => pos }),
      getTarget: () => undefined,
      isRunning: () => true,
      postMouse: (data) => mouseEvents.push(data),
      startDrag: () => {},
      stopDrag: () => {},
      postSpriteInfo: () => {},
    })

    controller.beginDrag(pointerEvent({ pointerId: 7, clientX: 240, clientY: 180 }))
    expect(mouseEvents.at(-1)?.isDown).toBe(true)

    // Pointer leaves canvas and is released outside without canvas pointerup firing.
    controller.updateMouse(pointerEvent({ pointerId: 7, clientX: 520, clientY: 180, buttons: 1 }))
    expect(mouseEvents.at(-1)?.isDown).toBe(true)

    env.mockWindow.dispatch('pointerup', pointerEvent({ pointerId: 7, clientX: 520, clientY: 180, buttons: 0 }))
    expect(mouseEvents.at(-1)?.isDown).toBe(false)
    expect(mouseEvents.at(-1)?.wasDragged).toBe(false)

    // Subsequent press transitions cleanly from false -> true.
    controller.beginDrag(pointerEvent({ pointerId: 8, clientX: 200, clientY: 160 }))
    expect(mouseEvents.at(-1)?.isDown).toBe(true)
    controller.dispose()
  })

  it('defers editor sprite dragging until drag threshold and suppresses click selection afterward', () => {
    const env = createMockEnvironment()
    restoreWindow = env.restore
    const canvas = createCanvas(480, 360)
    const calls: string[] = []
    const mouseEvents: Record<string, unknown>[] = []
    const sprite: ScratchTarget = {
      id: 'sprite1',
      name: 'Sprite1',
      isStage: false,
      x: 0,
      y: 0,
      draggable: false,
    } as ScratchTarget

    const controller = createStagePointerController({
      getCanvas: () => canvas,
      getRenderer: () => ({
        pick: () => {
          calls.push('pick')
          return 'sprite1'
        },
        getFencedPositionOfDrawable: (_id, pos) => pos,
      }),
      getTarget: () => {
        calls.push('getTarget')
        return sprite
      },
      isRunning: () => false,
      allowSelectOnClick: true,
      dragStoppedSprites: true,
      postMouse: (data) => mouseEvents.push(data),
      selectTarget: (id) => calls.push(`select:${id}`),
      startDrag: (id) => calls.push(`startDrag:${id}`),
      stopDrag: (id) => calls.push(`stopDrag:${id}`),
      postSpriteInfo: (data) => calls.push(`info:${Math.round(data.x)},${Math.round(data.y)}`),
    })

    controller.beginDrag(pointerEvent({ pointerId: 3, clientX: 240, clientY: 180 }))
    // No pick/startDrag on pointerdown alone.
    expect(calls).toEqual([])

    controller.moveDrag(pointerEvent({ pointerId: 3, clientX: 242, clientY: 181 }))
    expect(calls).toEqual([])

    controller.moveDrag(pointerEvent({ pointerId: 3, clientX: 260, clientY: 180 }))
    expect(calls).toEqual(['pick', 'getTarget', 'select:sprite1', 'startDrag:sprite1', 'info:20,0'])
    expect(canvas.captures.has(3)).toBe(true)

    controller.endDrag(pointerEvent({ pointerId: 3, buttons: 0, clientX: 260, clientY: 180 }))
    expect(calls).toEqual(['pick', 'getTarget', 'select:sprite1', 'startDrag:sprite1', 'info:20,0', 'stopDrag:sprite1'])
    expect(canvas.captures.has(3)).toBe(false)
    expect(mouseEvents.at(-1)?.wasDragged).toBe(true)

    // Subsequent click event from the browser is suppressed without re-picking.
    controller.pickSprite(pointerEvent({ clientX: 260, clientY: 180 }))
    expect(calls).toEqual(['pick', 'getTarget', 'select:sprite1', 'startDrag:sprite1', 'info:20,0', 'stopDrag:sprite1'])

    controller.dispose()
  })
})
