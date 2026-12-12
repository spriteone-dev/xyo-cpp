<script lang="ts">
  import { onDestroy, onMount, tick, untrack } from 'svelte'
  import { ScratchCanvasRenderer, ScratchVM, type RuntimeSnapshot } from '@hikkaku/vm'
  import StagePanel from './features/Stage/StagePanel.svelte'
  import { isShortcutTypingTarget } from './features/costumes/selection-shortcuts'
  import { scratchKeyName } from './features/input/scratch-key'
  import { createEditorContext, type EditorContext } from './lib/editor-context'
  import type { PlayerOptions } from './lib/player-types'
  import { createRuntimeAudioPlayer } from './lib/runtime-audio'
  import { RuntimeWorkerController } from './lib/runtime-worker'
  import {
    animateStageFullscreenTransition,
    applyMonitorSliderInput,
    createStageResizeSynchronizer,
    isQuestionInput,
    isScratchRuntimeKey,
    nextMonitorMode,
    promptMonitorSliderLimit,
    stagePointerData,
    stagePointerPosition,
  } from './lib/stage-interactions'

  let {
    context = createEditorContext(),
    options = {},
  }: {
    context?: EditorContext
    options?: PlayerOptions
  } = $props()

  const initialContext = untrack(() => context)
  const initialOptions = untrack(() => options)

  const vm = initialContext.vm
  // Legacy contexts can supply only a VM. Never mix it with a different pair.
  const backend = initialContext.backend?.vm === vm ? initialContext.backend : undefined
  const renderer = backend?.renderer ?? new ScratchCanvasRenderer()

  let playerRootNode = $state<HTMLDivElement | undefined>()
  let stageCanvas = $state<HTMLCanvasElement | undefined>()
  let attachedStageCanvas: HTMLCanvasElement | undefined
  let stageMounted = $state(false)
  let destroyed = false
  let runtimeInWorker = $state(false)
  const stageResizeSync = createStageResizeSynchronizer(
    () => renderer,
    () => !destroyed && stageMounted && !runtimeInWorker,
  )
  let applyingWorkerSnapshot = false
  let stageFullscreen = $state(false)
  let snapshot = $state.raw<RuntimeSnapshot>(vm.snapshot())
  let stageQuestion = $state<string | null>(null)
  let stageQuestionId = $state('')
  let questionSerial = 0
  let fps = $state(0)
  let llvmStats = $state.raw<{ ms: number; passed: number; total: number } | undefined>(undefined)
  let status = $state('Ready')
  let tickTimer: ReturnType<typeof setInterval> | undefined
  let llvmStatsTimer: ReturnType<typeof setInterval> | undefined
  let fpsFrameCount = 0
  let fpsWindowStart = typeof performance !== 'undefined' ? performance.now() : 0
  let runtimeUiRefreshAt = 0
  let stageSpriteDrag:
    | {
        targetId: string
        pointerId: number
        startClientX: number
        startClientY: number
        offsetX: number
        offsetY: number
        moved: boolean
      }
    | undefined
  let suppressNextStageClick = false
  const questionKeys = new Set<string>()
  const runtimeKeys = new Set<string>()

  function resolveColorScheme(requested = options.colorScheme): 'light' | 'dark' {
    if (requested === 'light' || requested === 'dark') return requested
    if (typeof document !== 'undefined') {
      const docTheme = document.documentElement.dataset.theme
      if (docTheme === 'light' || docTheme === 'dark') return docTheme
    }
    if (typeof window !== 'undefined') {
      const stored = window.localStorage.getItem('hikkaku-color-scheme')
      if (stored === 'light' || stored === 'dark') return stored
      return window.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'
    }
    return 'light'
  }

  let colorScheme = $state<'light' | 'dark'>(resolveColorScheme(initialOptions.colorScheme))

  const visibleMonitors = $derived(snapshot.project.monitors.filter((monitor) => monitor.visible))

  const runtimeAudio = createRuntimeAudioPlayer(vm, (message) => {
    status = message
  })

  function applyWorkerRuntimeSnapshot(next: RuntimeSnapshot, event = '') {
    const merged =
      event === 'WORKER_READY' || event === 'WORKER_SYNC'
        ? next
        : { ...next, selectedTargetId: snapshot.selectedTargetId }
    applyingWorkerSnapshot = true
    vm.applyRuntimeSnapshot(merged, { cloneProject: false })
    applyingWorkerSnapshot = false
    refresh(merged, 'worker')
    return merged
  }

  const runtimeWorker = new RuntimeWorkerController(
    vm,
    (next, event) => {
      applyWorkerRuntimeSnapshot(next, event)
      if (event === 'PROJECT_RUN_START') status = 'Running'
      if (event === 'PROJECT_RUN_STOP') status = 'Stopped'
    },
    (message) => {
      status = `Runtime worker error: ${message}`
    },
    (targetName, sound, next) => {
      applyWorkerRuntimeSnapshot(next)
      void runtimeAudio.playSound(targetName, sound)
    },
    (next) => {
      applyWorkerRuntimeSnapshot(next)
      runtimeAudio.stopAll()
    },
    (_id, _value, next) => {
      applyWorkerRuntimeSnapshot(next)
    },
    (nextFps) => {
      fps = nextFps
    },
    backend ? backend.worker === 'scratch' : !initialContext.backend && vm.constructor === ScratchVM,
    (payload) => updateStageQuestion(payload),
  )

  function refresh(next = vm.snapshot(), source: 'main' | 'worker' = 'main', draw = true) {
    snapshot = next
    if (draw && !runtimeInWorker) {
      requestAnimationFrame(() => {
        if (!destroyed && stageMounted) renderer.requestDraw(snapshot)
      })
    }
    if (runtimeInWorker && source === 'main' && !applyingWorkerSnapshot) {
      void runtimeWorker.sync(next)
    }
  }

  function refreshRuntimeFrame(next: RuntimeSnapshot) {
    const now = typeof performance !== 'undefined' ? performance.now() : Date.now()
    if (!next.running || now - runtimeUiRefreshAt > 250) {
      runtimeUiRefreshAt = now
      snapshot = next
    }
  }

  function resetFps() {
    fps = 0
    fpsFrameCount = 0
    fpsWindowStart = typeof performance !== 'undefined' ? performance.now() : 0
  }

  function countRuntimeFrame() {
    if (runtimeInWorker) return
    fpsFrameCount += 1
    const now = performance.now()
    if (now - fpsWindowStart < 500) return
    fps = Math.round((fpsFrameCount * 1000) / (now - fpsWindowStart))
    fpsFrameCount = 0
    fpsWindowStart = now
  }

  function updateStageQuestion(payload: { question?: string | null; questionId?: string | null; answer?: string }) {
    if ('question' in payload) {
      stageQuestionId = payload.questionId ?? `event-${++questionSerial}`
      stageQuestion = payload.question ?? null
    } else if ('answer' in payload) {
      stageQuestion = null
    }
  }

  const unsubscribers = [
    vm.on<{ question?: string | null; questionId?: string | null; answer?: string }>('QUESTION', updateStageQuestion),
    vm.on<{ message?: string }>('ERROR', (payload) => {
      status = payload?.message || 'Runtime error'
    }),
    vm.on<RuntimeSnapshot>('PROJECT_LOADED', (next) => {
      stageQuestion = null
      status = 'Project loaded'
      if (!runtimeInWorker) renderer.clearCachedCostumes?.()
      refresh(next)
    }),
    vm.on<RuntimeSnapshot>('PROJECT_CHANGED', (next) => {
      status = 'Project changed'
      refresh(next)
    }),
    vm.on<RuntimeSnapshot>('TARGETS_UPDATE', (next) => {
      if (next.running && !runtimeInWorker) refreshRuntimeFrame(next)
      else refresh(next, runtimeInWorker ? 'worker' : 'main')
    }),
    vm.on<RuntimeSnapshot>('WORKSPACE_UPDATE', (next) => refresh(next, runtimeInWorker ? 'worker' : 'main')),
    vm.on<RuntimeSnapshot>('BLOCKS_NEED_UPDATE', (next) => refresh(next, runtimeInWorker ? 'worker' : 'main')),
    vm.on<RuntimeSnapshot>('RUNTIME_STEP', (next) => {
      if (runtimeInWorker) refresh(next, 'main', false)
      else refreshRuntimeFrame(next)
      if (next.running) countRuntimeFrame()
    }),
    vm.on<RuntimeSnapshot>('PROJECT_RUN_START', (next) => {
      status = 'Running'
      resetFps()
      refresh(next)
    }),
    vm.on<RuntimeSnapshot>('PROJECT_RUN_STOP', (next) => {
      status = 'Stopped'
      resetFps()
      refresh(next)
    }),
  ]

  function startProject() {
    stageQuestion = null
    const audioContext = runtimeAudio.ensureContext()
    void audioContext.resume().catch(() => undefined)
    if (runtimeInWorker) runtimeWorker.greenFlag()
    else vm.greenFlag()
  }

  function stopProject() {
    stageQuestion = null
    runtimeAudio.stopAll()
    if (runtimeInWorker) runtimeWorker.stopAll()
    else vm.stopAll()
    resetFps()
  }

  function stepProjectRuntime() {
    const audioContext = runtimeAudio.ensureContext()
    void audioContext.resume().catch(() => undefined)
    if (runtimeInWorker) runtimeWorker.step()
    else {
      try {
        vm.step()
      } catch (error) {
        status = error instanceof Error ? error.message : String(error)
      }
    }
  }

  function toggleStageFullscreen() {
    const prefersReducedMotion = typeof window !== 'undefined' && window.matchMedia('(prefers-reduced-motion: reduce)').matches
    const stageFrame = playerRootNode?.querySelector<HTMLElement>('.stage-preview-frame')
    const firstRect = !prefersReducedMotion && stageFrame ? stageFrame.getBoundingClientRect() : null
    stageFullscreen = !stageFullscreen
    tick().then(() => {
      if (destroyed) return
      renderer.requestDraw(snapshot)
      animateStageFullscreenTransition(playerRootNode, firstRect)
    })
  }

  function pickSprite(event: MouseEvent) {
    if (suppressNextStageClick) {
      suppressNextStageClick = false
      event.preventDefault()
    }
  }

  function updateMouse(event: MouseEvent | PointerEvent, patch: Record<string, unknown> = {}) {
    if (!stageCanvas) return
    const data = {
      ...stagePointerData(stageCanvas, event),
      isDown: event.buttons > 0,
      down: event.buttons > 0,
      buttons: event.buttons,
      ...patch,
    }
    if (runtimeInWorker) runtimeWorker.postMouse(data)
    else vm.postMouse(data)
  }

  function beginStageSpriteDrag(event: PointerEvent) {
    if (!stageCanvas) return
    suppressNextStageClick = false
    updateMouse(event)
    if (stageSpriteDrag) cancelStageSpriteDrag()
    if (event.button !== 0) return
    const { x, y } = stagePointerPosition(stageCanvas, event)
    const picked = renderer.pick(x, y)
    if (!picked) return
    const target = vm.getTarget(picked)
    if (!target || target.isStage || !target.draggable) return
    const targetId = target.id ?? target.name
    if (runtimeInWorker) runtimeWorker.startDrag(targetId)
    else vm.startDrag(targetId)
    stageCanvas.setPointerCapture(event.pointerId)
    stageSpriteDrag = {
      targetId,
      pointerId: event.pointerId,
      startClientX: event.clientX,
      startClientY: event.clientY,
      offsetX: x - (target.x ?? 0),
      offsetY: y - (target.y ?? 0),
      moved: false,
    }
  }

  function dragStageSprite(event: PointerEvent) {
    if (!stageCanvas) return
    updateMouse(event)
    if (!stageSpriteDrag || stageSpriteDrag.pointerId !== event.pointerId) return
    if (!stageSpriteDrag.moved && Math.hypot(event.clientX - stageSpriteDrag.startClientX, event.clientY - stageSpriteDrag.startClientY) < 4) return
    const { x, y } = stagePointerPosition(stageCanvas, event)
    const next = renderer.getFencedPositionOfDrawable(stageSpriteDrag.targetId, [
      x - stageSpriteDrag.offsetX,
      y - stageSpriteDrag.offsetY,
    ])
    const target = vm.getTarget(stageSpriteDrag.targetId)
    if (!target) return
    if (Math.abs((target.x ?? 0) - next[0]) > 0.01 || Math.abs((target.y ?? 0) - next[1]) > 0.01) {
      stageSpriteDrag.moved = true
      const data = { targetId: stageSpriteDrag.targetId, x: next[0], y: next[1] }
      if (runtimeInWorker) runtimeWorker.postSpriteInfo(data)
      else vm.postSpriteInfo(data)
    }
  }

  function endStageSpriteDrag(event: PointerEvent) {
    updateMouse(event, { wasDragged: stageSpriteDrag?.moved === true })
    if (!stageSpriteDrag || stageSpriteDrag.pointerId !== event.pointerId) return
    suppressNextStageClick = true
    if (runtimeInWorker) runtimeWorker.stopDrag(stageSpriteDrag.targetId)
    else vm.stopDrag(stageSpriteDrag.targetId)
    if (stageCanvas?.hasPointerCapture(event.pointerId)) stageCanvas.releasePointerCapture(event.pointerId)
    stageSpriteDrag = undefined
  }

  function cancelStageSpriteDrag(event?: PointerEvent | Event) {
    if (!stageSpriteDrag) return
    if (runtimeInWorker) runtimeWorker.stopDrag(stageSpriteDrag.targetId)
    else vm.stopDrag(stageSpriteDrag.targetId)
    const pointerId = event instanceof PointerEvent ? event.pointerId : stageSpriteDrag.pointerId
    if (stageCanvas?.hasPointerCapture?.(pointerId)) stageCanvas.releasePointerCapture(pointerId)
    stageSpriteDrag = undefined
  }

  function clearQuestionKeys() {
    questionKeys.clear()
    runtimeKeys.clear()
  }

  function handleKeyDown(event: KeyboardEvent) {
    if (isQuestionInput(event.target)) {
      questionKeys.add(event.code || event.key)
      return
    }
    if (isShortcutTypingTarget(event.target)) return
    if (isScratchRuntimeKey(event)) event.preventDefault()
    runtimeKeys.add(event.code || event.key)
    const data = { key: scratchKeyName(event), isDown: true, pressed: true }
    if (runtimeInWorker) runtimeWorker.postKeyboard(data)
    else vm.postKeyboard(data)
  }

  function handleKeyUp(event: KeyboardEvent) {
    const key = event.code || event.key
    const questionKey = questionKeys.delete(key)
    const runtimeKey = runtimeKeys.delete(key)
    if (!runtimeKey && (questionKey || isQuestionInput(event.target))) return
    if (!runtimeKey && isShortcutTypingTarget(event.target)) return
    if (isScratchRuntimeKey(event)) event.preventDefault()
    const data = { key: scratchKeyName(event), isDown: false, pressed: false }
    if (runtimeInWorker) runtimeWorker.postKeyboard(data)
    else vm.postKeyboard(data)
  }

  function cycleMonitorMode(id: string) {
    const next = nextMonitorMode(snapshot.project.monitors, id)
    if (next) setMonitorMode(id, next)
  }

  function setMonitorMode(id: string, mode: string) {
    vm.setMonitorMode(id, mode)
    status = `Monitor ${mode}`
  }

  function hideMonitor(id: string) {
    vm.setMonitorVisible(id, false)
    status = 'Monitor hidden'
  }

  function editMonitorSliderLimit(id: string, field: 'sliderMin' | 'sliderMax') {
    const label = promptMonitorSliderLimit(vm, snapshot.project.monitors, id, field)
    if (label) status = `Monitor ${label} updated`
  }

  function updateMonitorSlider(id: string, field: 'sliderMin' | 'sliderMax', event: Event) {
    applyMonitorSliderInput(vm, snapshot.project.monitors, id, field, event)
  }

  $effect(() => {
    colorScheme = resolveColorScheme(options.colorScheme)
  })

  $effect(() => {
    if (stageMounted && stageCanvas && stageCanvas !== attachedStageCanvas) {
      attachedStageCanvas = stageCanvas
      stageResizeSync.reset()
      if (runtimeInWorker) runtimeWorker.attachCanvas(stageCanvas, snapshot)
      else {
        renderer.attachCanvas(stageCanvas)
        renderer.requestDraw(snapshot)
      }
    }
  })

  $effect(() => {
    if (stageMounted && stageCanvas && !runtimeInWorker && !snapshot.running) {
      renderer.requestDraw(snapshot)
    }
  })

  let themeObserver: MutationObserver | undefined

  onMount(() => {
    if (!stageCanvas) return
    try {
      runtimeInWorker = runtimeWorker.attachCanvas(stageCanvas, snapshot)
      if (!runtimeInWorker) renderer.attachCanvas(stageCanvas)
      attachedStageCanvas = stageCanvas
      vm.attachRenderer(renderer)
      vm.attachAudioEngine(runtimeAudio.audioEngine)
      stageMounted = true
    } catch (cause) {
      if (!initialOptions.onInitializationError) throw cause
      initialOptions.onInitializationError(cause)
      return
    }

    if (!runtimeInWorker && backend?.executionDriver !== 'backend') {
      tickTimer = setInterval(() => {
        if (vm.isRunning()) vm.step()
      }, 1000 / 30)
    }

    if (backend?.llvmStats) {
      llvmStatsTimer = setInterval(() => {
        const next = backend.llvmStats?.()
        if (next) llvmStats = next
      }, 250)
    }

    if (typeof MutationObserver !== 'undefined' && typeof document !== 'undefined') {
      themeObserver = new MutationObserver(() => {
        if (!options.colorScheme || options.colorScheme === 'system') {
          colorScheme = resolveColorScheme(options.colorScheme)
        }
      })
      themeObserver.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] })
    }

    window.addEventListener('keydown', handleKeyDown, { capture: true })
    window.addEventListener('keyup', handleKeyUp, { capture: true })
    window.addEventListener('blur', cancelStageSpriteDrag)
    window.addEventListener('blur', clearQuestionKeys)

    if (initialOptions.autoplay) startProject()
  })

  onDestroy(() => {
    destroyed = true
    stageMounted = false
    themeObserver?.disconnect()
    if (typeof window !== 'undefined') {
      window.removeEventListener('keydown', handleKeyDown, { capture: true })
      window.removeEventListener('keyup', handleKeyUp, { capture: true })
      window.removeEventListener('blur', cancelStageSpriteDrag)
      window.removeEventListener('blur', clearQuestionKeys)
    }
    unsubscribers.forEach((unsubscribe) => unsubscribe())
    if (tickTimer) clearInterval(tickTimer)
    if (llvmStatsTimer) clearInterval(llvmStatsTimer)
    runtimeWorker.dispose()
    renderer.dispose()
    void Promise.resolve().then(() => backend?.dispose?.()).catch((error) => console.error('Runtime backend disposal failed', error))
    runtimeAudio.dispose()
  })
</script>

<div
  bind:this={playerRootNode}
  data-editor-root
  data-testid="xyo-player-root"
  data-color-scheme={colorScheme}
  class={`flex flex-col bg-[#e8f1fc] text-slate-800 ${stageFullscreen ? 'fixed inset-0 z-50 overflow-auto' : 'w-full rounded-xl border border-[#b8c6d8]'}`}
>
  <StagePanel
    bind:stageCanvas
    {stageFullscreen}
    {snapshot}
    {fps}
    {llvmStats}
    {visibleMonitors}
    question={stageQuestion}
    questionId={stageQuestionId}
    headerRight={options.headerRight ?? null}
    seeInside={options.seeInside ?? null}
    onStageResize={stageMounted && !runtimeInWorker ? stageResizeSync.resize : undefined}
    answerQuestion={(answer) => {
      if (runtimeInWorker) {
        stageQuestion = null
        runtimeWorker.answerPrompt(answer)
      } else {
        vm.answerPrompt(answer)
      }
    }}
    {toggleStageFullscreen}
    {pickSprite}
    {updateMouse}
    {beginStageSpriteDrag}
    {dragStageSprite}
    {endStageSpriteDrag}
    {cancelStageSpriteDrag}
    {cycleMonitorMode}
    {setMonitorMode}
    {hideMonitor}
    {editMonitorSliderLimit}
    {updateMonitorSlider}
    greenFlag={startProject}
    stopAll={stopProject}
    stepRuntime={stepProjectRuntime}
  />
  <span class="sr-only" aria-live="polite">{status}</span>
</div>
