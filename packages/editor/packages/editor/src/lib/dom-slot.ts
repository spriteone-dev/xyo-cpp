export type DomSlot =
  | Element
  | ((container: HTMLElement) => (() => void) | void)

/**
 * Svelte action that mounts either a DOM Element or a callback-managed subtree
 * into `node`, preserving mounted state across unrelated updates and running
 * any returned cleanup function when the slot changes or unmounts.
 */
export function mountDomSlot(node: HTMLElement, slot: DomSlot | null | undefined) {
  let currentSlot: DomSlot | null | undefined
  let cleanup: (() => void) | undefined

  const teardown = () => {
    const fn = cleanup
    cleanup = undefined
    if (fn) {
      try {
        fn()
      } catch (error) {
        console.error('Slot cleanup failed', error)
      }
    }
    node.replaceChildren()
  }

  const apply = (nextSlot: DomSlot | null | undefined) => {
    if (nextSlot === currentSlot) return
    teardown()
    currentSlot = nextSlot
    if (!nextSlot) return
    if (typeof nextSlot === 'function') {
      const result = nextSlot(node)
      if (typeof result === 'function') cleanup = result
    } else {
      node.replaceChildren(nextSlot)
    }
  }

  apply(slot)
  return {
    update: apply,
    destroy() {
      teardown()
      currentSlot = undefined
    },
  }
}
