import { afterEach, describe, expect, it } from 'bun:test'
import { createEditorContext, type EditorHeaderConfig } from '../src/lib/editor-context'
import { mountDomSlot } from '../src/lib/dom-slot'
import { createStageResizeSynchronizer } from '../src/lib/stage-interactions'
import type { RuntimeRenderer } from '../src/lib/runtime-backends'

function createMockNode() {
  const node = {
    children: [] as unknown[],
    replaceChildren(...items: unknown[]) {
      node.children = items
    },
  }
  return node as unknown as HTMLElement & { children: unknown[] }
}

describe('editor header slots and mountDomSlot', () => {
  it('propagates header.center and header.actions through updateHeader without clobbering sibling slots', () => {
    const centerEl = { tagName: 'INPUT' } as unknown as Element
    const actionsFn = () => () => {}
    const context = createEditorContext({
      header: {
        center: centerEl,
        signUp: { hidden: true },
      },
    })

    const snapshots: EditorHeaderConfig[] = []
    const unsubscribe = context.subscribeHeader?.((header) => snapshots.push(header))
    expect(snapshots).toHaveLength(1)
    expect(snapshots[0]?.center).toBe(centerEl)
    expect(snapshots[0]?.actions).toBeUndefined()

    context.updateHeader?.({ actions: actionsFn })
    expect(snapshots).toHaveLength(2)
    expect(snapshots[1]?.center).toBe(centerEl)
    expect(snapshots[1]?.actions).toBe(actionsFn)
    expect(snapshots[1]?.signUp?.hidden).toBe(true)

    context.updateHeader?.({ center: null })
    expect(snapshots).toHaveLength(3)
    expect(snapshots[2]?.center).toBeNull()
    expect(snapshots[2]?.actions).toBe(actionsFn)

    unsubscribe?.()
  })

  it('mounts callbacks, skips identical updates, and cleans up on change or destroy', () => {
    const node = createMockNode()
    let mounts = 0
    let cleanups = 0
    const childA = { id: 'a' }
    const childB = { id: 'b' }

    const slotA = (container: HTMLElement) => {
      mounts += 1
      container.replaceChildren(childA as unknown as Node)
      return () => {
        cleanups += 1
      }
    }
    const slotB = (container: HTMLElement) => {
      mounts += 1
      container.replaceChildren(childB as unknown as Node)
      return () => {
        cleanups += 1
      }
    }

    const action = mountDomSlot(node, slotA)
    expect(mounts).toBe(1)
    expect(cleanups).toBe(0)
    expect(node.children).toEqual([childA])

    // Passing the same reference (e.g. unrelated updateHeader) must not remount.
    action.update(slotA)
    expect(mounts).toBe(1)
    expect(cleanups).toBe(0)

    // Switching to another callback tears down the previous one first.
    action.update(slotB)
    expect(mounts).toBe(2)
    expect(cleanups).toBe(1)
    expect(node.children).toEqual([childB])

    // Unmounting runs cleanup and clears the container.
    action.destroy()
    expect(cleanups).toBe(2)
    expect(node.children).toEqual([])
  })

  it('mounts and replaces raw Element slots cleanly', () => {
    const node = createMockNode()
    const el1 = { id: 'el1' } as unknown as Element
    const el2 = { id: 'el2' } as unknown as Element

    const action = mountDomSlot(node, el1)
    expect(node.children).toEqual([el1])

    action.update(el1)
    expect(node.children).toEqual([el1])

    action.update(el2)
    expect(node.children).toEqual([el2])

    action.update(null)
    expect(node.children).toEqual([])

    action.destroy()
    expect(node.children).toEqual([])
  })
})

describe('createStageResizeSynchronizer', () => {
  const originalWindow = globalThis.window

  afterEach(() => {
    if (originalWindow === undefined) delete (globalThis as { window?: unknown }).window
    else Object.defineProperty(globalThis, 'window', { configurable: true, value: originalWindow })
  })

  it('forwards DPR-snapped CSS pixel sizes, deduplicates identical DPR+dimensions, and reacts to DPR changes', () => {
    const resizeCalls: Array<[number, number]> = []
    let active = false
    let dpr = 1
    Object.defineProperty(globalThis, 'window', {
      configurable: true,
      value: {
        get devicePixelRatio() {
          return dpr
        },
      },
    })

    const renderer = {
      resize(width: number, height: number) {
        resizeCalls.push([width, height])
      },
    } as unknown as RuntimeRenderer

    const sync = createStageResizeSynchronizer(() => renderer, () => active)

    sync.resize(540, 405)
    expect(resizeCalls).toEqual([])

    active = true
    sync.resize(540.4, 405.2)
    sync.resize(540.2, 405.4)
    expect(resizeCalls).toEqual([[540, 405]])

    dpr = 2
    sync.resize(507.183, 380.183)
    expect(resizeCalls).toEqual([
      [540, 405],
      [507, 380],
    ])

    sync.resize(507.4, 380.4)
    expect(resizeCalls).toEqual([
      [540, 405],
      [507, 380],
      [507.5, 380.5],
    ])

    sync.reset()
    sync.resize(507.4, 380.4)
    expect(resizeCalls).toEqual([
      [540, 405],
      [507, 380],
      [507.5, 380.5],
      [507.5, 380.5],
    ])
  })
})
