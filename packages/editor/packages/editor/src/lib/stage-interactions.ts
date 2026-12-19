import type { RuntimeSnapshot, ScratchTarget } from '@hikkaku/vm'
import type { RuntimeRenderer, RuntimeVM } from './runtime-backends'

export type StageMonitor = RuntimeSnapshot['project']['monitors'][number]

export function stagePointerData(stageCanvas: HTMLCanvasElement, event: MouseEvent | PointerEvent) {
  const rect = stageCanvas.getBoundingClientRect()
  const canvasX = event.clientX - rect.left
  const canvasY = event.clientY - rect.top
  return {
    x: canvasX,
    y: canvasY,
    scratchX: rect.width > 0 ? (canvasX / rect.width) * 480 - 240 : 0,
    scratchY: rect.height > 0 ? 180 - (canvasY / rect.height) * 360 : 0,
    canvasWidth: rect.width,
    canvasHeight: rect.height,
  }
}

export function stagePointerPosition(stageCanvas: HTMLCanvasElement, event: MouseEvent | PointerEvent): { x: number; y: number } {
  const data = stagePointerData(stageCanvas, event)
  return { x: data.scratchX, y: data.scratchY }
}

export function isQuestionInput(target: EventTarget | null): boolean {
  return target instanceof HTMLInputElement && target.dataset.testid === 'stage-answer-input'
}

export function isScratchRuntimeKey(event: KeyboardEvent): boolean {
  return event.key === 'ArrowUp' || event.key === 'ArrowDown' || event.key === 'ArrowLeft' || event.key === 'ArrowRight' || event.key === ' '
}

export function nextMonitorMode(monitors: StageMonitor[], id: string): string | undefined {
  const monitor = monitors.find((item) => item.id === id)
  if (!monitor) return undefined
  const modes = monitor.opcode === 'data_listcontents' ? ['list'] : ['default', 'large', 'slider']
  return modes[(modes.indexOf(monitor.mode) + 1) % modes.length] ?? 'default'
}

export function promptMonitorSliderLimit(vm: RuntimeVM, monitors: StageMonitor[], id: string, field: 'sliderMin' | 'sliderMax'): string | undefined {
  const monitor = monitors.find((item) => item.id === id)
  if (!monitor) return undefined
  const current = field === 'sliderMin' ? monitor.sliderMin ?? 0 : monitor.sliderMax ?? 100
  const label = field === 'sliderMin' ? '最小値' : '最大値'
  const nextText = window.prompt(label, String(current))
  if (nextText === null) return undefined
  const value = Number(nextText)
  if (!Number.isFinite(value)) return undefined
  const min = field === 'sliderMin' ? value : Number(monitor.sliderMin ?? 0)
  const max = field === 'sliderMax' ? value : Number(monitor.sliderMax ?? 100)
  vm.setMonitorSliderRange(id, min, max, monitor.isDiscrete === true)
  return label
}

export function applyMonitorSliderInput(vm: RuntimeVM, monitors: StageMonitor[], id: string, field: 'sliderMin' | 'sliderMax', event: Event): void {
  const monitor = monitors.find((item) => item.id === id)
  if (!monitor) return
  const value = Number((event.currentTarget as HTMLInputElement).value)
  const min = field === 'sliderMin' ? value : Number(monitor.sliderMin ?? 0)
  const max = field === 'sliderMax' ? value : Number(monitor.sliderMax ?? 100)
  vm.setMonitorSliderRange(id, min, max, monitor.isDiscrete === true)
}

export function animateStageFullscreenTransition(container: HTMLElement | undefined, firstRect: DOMRect | null): void {
  const nextStageFrame = container?.querySelector<HTMLElement>('.stage-preview-frame')
  if (!firstRect || !nextStageFrame || firstRect.width <= 0 || firstRect.height <= 0) return
  const lastRect = nextStageFrame.getBoundingClientRect()
  if (lastRect.width <= 0 || lastRect.height <= 0) return
  const dx = firstRect.left - lastRect.left
  const dy = firstRect.top - lastRect.top
  const sx = firstRect.width / lastRect.width
  const sy = firstRect.height / lastRect.height
  nextStageFrame.animate(
    [
      { transformOrigin: 'top left', transform: `translate(${dx}px, ${dy}px) scale(${sx}, ${sy})` },
      { transformOrigin: 'top left', transform: 'translate(0, 0) scale(1, 1)' },
    ],
    { duration: 220, easing: 'cubic-bezier(0.22, 1, 0.36, 1)' },
  )
}

/**
 * Deduplicates stage resize calls by DPR-snapped CSS dimensions and devicePixelRatio
 * (matching TurboWarp Scaffolding's relayout) while passing CSS pixel dimensions
 * through to renderers (RenderWebGL scales by DPR internally).
 */
export function createStageResizeSynchronizer(
  getRenderer: () => RuntimeRenderer | undefined,
  canResize: () => boolean,
): { resize: (width: number, height: number) => void; reset: () => void } {
  let lastResizeKey = ''
  return {
    resize(width: number, height: number) {
      if (!canResize()) return
      const renderer = getRenderer()
      if (!renderer?.resize) return
      const dpr =
        typeof window !== 'undefined' && Number.isFinite(window.devicePixelRatio) && window.devicePixelRatio > 0
          ? window.devicePixelRatio
          : 1
      const snappedWidth = Math.max(1 / dpr, Math.round(width * dpr) / dpr)
      const snappedHeight = Math.max(1 / dpr, Math.round(height * dpr) / dpr)
      const key = `${snappedWidth}x${snappedHeight}@${dpr}`
      if (key === lastResizeKey) return
      lastResizeKey = key
      renderer.resize(snappedWidth, snappedHeight)
    },
    reset() {
      lastResizeKey = ''
    },
  }
}

export interface StagePointerControllerOptions {
  getCanvas: () => HTMLCanvasElement | undefined
  getRenderer: () => Pick<RuntimeRenderer, 'pick' | 'getFencedPositionOfDrawable'>
  getTarget: (id: string) => ScratchTarget | undefined
  isRunning: () => boolean
  allowSelectOnClick?: boolean
  dragStoppedSprites?: boolean
  postMouse: (data: Record<string, unknown>) => void
  selectTarget?: (targetId: string) => void
  startDrag: (targetId: string) => void
  stopDrag: (targetId: string) => void
  postSpriteInfo: (data: { targetId: string; x: number; y: number }) => void
}

export interface StagePointerController {
  pickSprite: (event: MouseEvent) => void
  updateMouse: (event: MouseEvent | PointerEvent) => void
  beginDrag: (event: PointerEvent) => void
  moveDrag: (event: PointerEvent) => void
  endDrag: (event: PointerEvent) => void
  cancelDrag: (event?: PointerEvent | Event) => void
  dispose: () => void
}

const DRAG_THRESHOLD_PX = 4

function pointerButtonMask(button: number): number {
  if (button === 0) return 1
  if (button === 2) return 2
  if (button === 1) return 4
  return 0
}

/**
 * Coordinates stage mouse reporting, deferred sprite dragging, and click target
 * selection without running expensive picking or VM snapshots on ordinary clicks.
 */
export function createStagePointerController(options: StagePointerControllerOptions): StagePointerController {
  let downPointerId: number | null = null
  let dragCandidate:
    | {
        pointerId: number
        startClientX: number
        startClientY: number
        startScratchX: number
        startScratchY: number
        checked: boolean
      }
    | undefined
  let activeDrag:
    | {
        targetId: string
        pointerId: number
        offsetX: number
        offsetY: number
        lastX: number
        lastY: number
        moved: boolean
      }
    | undefined
  let suppressNextClick = false
  let lastDownPoint: { x: number; y: number; canvasWidth: number; canvasHeight: number } | undefined

  const detachWindowListeners = () => {
    if (typeof window === 'undefined') return
    window.removeEventListener('pointerup', handleWindowPointerUp)
    window.removeEventListener('pointercancel', handleWindowPointerUp)
    window.removeEventListener('blur', handleWindowBlur)
  }

  const attachWindowListeners = () => {
    if (typeof window === 'undefined') return
    window.addEventListener('pointerup', handleWindowPointerUp)
    window.addEventListener('pointercancel', handleWindowPointerUp)
    window.addEventListener('blur', handleWindowBlur)
  }

  const sendMouse = (
    canvas: HTMLCanvasElement,
    event: MouseEvent | PointerEvent,
    down: boolean,
    patch: Record<string, unknown> = {},
  ) => {
    const pointer = stagePointerData(canvas, event)
    const button = typeof event.button === 'number' ? event.button : 0
    const buttons = typeof event.buttons === 'number'
      ? (down ? (event.buttons > 0 ? event.buttons : pointerButtonMask(button) || 1) : event.buttons)
      : (down ? 1 : 0)
    options.postMouse({
      ...pointer,
      button,
      buttons,
      isDown: down,
      down,
      ...patch,
    })
    return pointer
  }

  const releaseCapture = (pointerId: number) => {
    const canvas = options.getCanvas()
    try {
      if (canvas?.hasPointerCapture?.(pointerId)) canvas.releasePointerCapture(pointerId)
    } catch {
      // Synthetic or detached pointers may not hold active capture.
    }
  }

  const stopActiveDrag = (pointerId?: number) => {
    if (!activeDrag) return
    const targetId = activeDrag.targetId
    const id = pointerId ?? activeDrag.pointerId
    activeDrag = undefined
    options.stopDrag(targetId)
    releaseCapture(id)
  }

  const applyDragMove = (canvas: HTMLCanvasElement, event: PointerEvent) => {
    if (!activeDrag || activeDrag.pointerId !== event.pointerId) return
    const { x, y } = stagePointerPosition(canvas, event)
    const next = options.getRenderer().getFencedPositionOfDrawable(activeDrag.targetId, [
      x - activeDrag.offsetX,
      y - activeDrag.offsetY,
    ])
    if (Math.abs(activeDrag.lastX - next[0]) > 0.01 || Math.abs(activeDrag.lastY - next[1]) > 0.01) {
      activeDrag.moved = true
      activeDrag.lastX = next[0]
      activeDrag.lastY = next[1]
      options.postSpriteInfo({ targetId: activeDrag.targetId, x: next[0], y: next[1] })
    }
  }

  const releasePointerPress = (event?: PointerEvent) => {
    const canvas = options.getCanvas()
    const wasDragged = activeDrag?.moved === true
    if (activeDrag) {
      suppressNextClick = true
      stopActiveDrag(event?.pointerId)
    }
    dragCandidate = undefined
    const hadPress = downPointerId !== null
    downPointerId = null
    detachWindowListeners()
    if (!hadPress) return
    if (canvas && event) {
      sendMouse(canvas, event, false, { buttons: 0, wasDragged })
    } else if (lastDownPoint) {
      options.postMouse({
        ...lastDownPoint,
        scratchX: lastDownPoint.canvasWidth > 0 ? (lastDownPoint.x / lastDownPoint.canvasWidth) * 480 - 240 : 0,
        scratchY: lastDownPoint.canvasHeight > 0 ? 180 - (lastDownPoint.y / lastDownPoint.canvasHeight) * 360 : 0,
        button: 0,
        buttons: 0,
        isDown: false,
        down: false,
        wasDragged,
      })
    }
    lastDownPoint = undefined
  }

  function handleWindowPointerUp(event: PointerEvent) {
    if (downPointerId === null || event.pointerId !== downPointerId) return
    releasePointerPress(event)
  }

  function handleWindowBlur() {
    cancelDrag()
  }

  function cancelDrag(event?: PointerEvent | Event) {
    const pointerEvent = typeof PointerEvent !== 'undefined' && event instanceof PointerEvent ? event : undefined
    if (activeDrag) stopActiveDrag(pointerEvent?.pointerId)
    dragCandidate = undefined
    if (downPointerId !== null) {
      releasePointerPress(pointerEvent)
    }
  }

  return {
    pickSprite(event: MouseEvent) {
      if (suppressNextClick) {
        suppressNextClick = false
        event.preventDefault()
        return
      }
      if (!options.allowSelectOnClick || options.isRunning()) return
      const canvas = options.getCanvas()
      if (!canvas) return
      const { x, y } = stagePointerPosition(canvas, event)
      const picked = options.getRenderer().pick(x, y)
      if (picked) options.selectTarget?.(picked)
    },

    updateMouse(event: MouseEvent | PointerEvent) {
      const canvas = options.getCanvas()
      if (!canvas) return
      const isDown = downPointerId !== null ? (event.buttons > 0 || (typeof PointerEvent !== 'undefined' && event instanceof PointerEvent && event.pointerType !== 'mouse')) : event.buttons > 0
      sendMouse(canvas, event, isDown)
    },

    beginDrag(event: PointerEvent) {
      const canvas = options.getCanvas()
      if (!canvas) return
      suppressNextClick = false
      if (activeDrag || dragCandidate || downPointerId !== null) cancelDrag()
      const pointer = sendMouse(canvas, event, true)
      downPointerId = event.pointerId
      lastDownPoint = {
        x: pointer.x,
        y: pointer.y,
        canvasWidth: pointer.canvasWidth,
        canvasHeight: pointer.canvasHeight,
      }
      attachWindowListeners()
      if (event.button !== 0) return
      dragCandidate = {
        pointerId: event.pointerId,
        startClientX: event.clientX,
        startClientY: event.clientY,
        startScratchX: pointer.scratchX,
        startScratchY: pointer.scratchY,
        checked: false,
      }
    },

    moveDrag(event: PointerEvent) {
      const canvas = options.getCanvas()
      if (!canvas) return
      if (downPointerId === event.pointerId && event.pointerType === 'mouse' && event.buttons === 0) {
        releasePointerPress(event)
        return
      }
      const isDown = downPointerId !== null || event.buttons > 0
      sendMouse(canvas, event, isDown)

      if (dragCandidate && !dragCandidate.checked && dragCandidate.pointerId === event.pointerId) {
        const distance = Math.hypot(event.clientX - dragCandidate.startClientX, event.clientY - dragCandidate.startClientY)
        if (distance < DRAG_THRESHOLD_PX) return
        dragCandidate.checked = true
        const picked = options.getRenderer().pick(dragCandidate.startScratchX, dragCandidate.startScratchY)
        if (!picked) return
        const target = options.getTarget(picked)
        const running = options.isRunning()
        const canDrag = Boolean(target && !target.isStage && ((options.dragStoppedSprites && !running) || target.draggable))
        if (!target || !canDrag) return
        const targetId = target.id ?? target.name
        if (options.allowSelectOnClick && !running) options.selectTarget?.(targetId)
        options.startDrag(targetId)
        try {
          canvas.setPointerCapture?.(event.pointerId)
        } catch {
          // Capture may be unavailable for synthetic events.
        }
        const initialX = target.x ?? 0
        const initialY = target.y ?? 0
        activeDrag = {
          targetId,
          pointerId: event.pointerId,
          offsetX: dragCandidate.startScratchX - initialX,
          offsetY: dragCandidate.startScratchY - initialY,
          lastX: initialX,
          lastY: initialY,
          moved: false,
        }
        applyDragMove(canvas, event)
        return
      }

      applyDragMove(canvas, event)
    },

    endDrag(event: PointerEvent) {
      const canvas = options.getCanvas()
      if (downPointerId === null || downPointerId === event.pointerId) {
        if (downPointerId === event.pointerId) {
          releasePointerPress(event)
        } else {
          if (activeDrag && activeDrag.pointerId === event.pointerId) {
            const wasDragged = activeDrag.moved
            suppressNextClick = true
            stopActiveDrag(event.pointerId)
            dragCandidate = undefined
            if (canvas) sendMouse(canvas, event, false, { buttons: 0, wasDragged })
          } else {
            dragCandidate = undefined
            if (canvas) sendMouse(canvas, event, false, { buttons: 0, wasDragged: false })
          }
        }
      }
    },

    cancelDrag,

    dispose() {
      cancelDrag()
      detachWindowListeners()
    },
  }
}
