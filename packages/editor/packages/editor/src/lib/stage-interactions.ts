import type { RuntimeSnapshot } from '@hikkaku/vm'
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
