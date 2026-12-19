import * as Blockly from 'blockly/core'

/** Animate a non-interactive snapshot while Blockly disposes the real menu immediately. */
export function animateDropdownClose() {
  if (typeof document === 'undefined' || window.matchMedia?.('(prefers-reduced-motion: reduce)').matches) return
  const content = Blockly.DropDownDiv.getContentDiv()
  const original = content?.closest<HTMLElement>('.blocklyDropDownDiv')
  if (!original || !content.querySelector('.blocklyDropdownMenu')) return
  const rect = original.getBoundingClientRect()
  if (!rect.width || !rect.height || typeof original.animate !== 'function') return
  const clone = original.cloneNode(true) as HTMLElement
  clone.removeAttribute('id')
  clone.querySelectorAll('[id]').forEach((element) => element.removeAttribute('id'))
  clone.setAttribute('aria-hidden', 'true')
  clone.inert = true
  Object.assign(clone.style, {
    position: 'fixed', left: `${rect.left}px`, top: `${rect.top}px`,
    width: `${rect.width}px`, height: `${rect.height}px`, boxSizing: 'border-box',
    transform: 'none', opacity: '1', display: 'block', pointerEvents: 'none', zIndex: '100001',
    transition: 'none',
  })
  document.body.appendChild(clone)
  const originalMenu = original.querySelector<HTMLElement>('.blocklyDropdownMenu')
  const cloneMenu = clone.querySelector<HTMLElement>('.blocklyDropdownMenu')
  if (originalMenu && cloneMenu) cloneMenu.scrollTop = originalMenu.scrollTop
  const animation = clone.animate([{ opacity: 1 }, { opacity: 0, transform: 'scale(0.98)' }], { duration: 150, easing: 'ease-out' })
  animation.onfinish = animation.oncancel = () => clone.remove()
}
