// Fail-closed audit for the sidebar numeric-property helpers (post-fix).
//
// Contract under test:
// - setVectorNumericAttribute is ABSOLUTE in the displayed coordinates
//   (vectorObjectGeometry + UI 0/0/100/100 fallbacks) and returns boolean:
//   true = DOM changed (Editor commits one history entry), false = no-op or
//   refused (Editor skips history, Undo/Redo untouched).
// - Singular world CTMs (scale(0), scale(0 1), rank-1, own-singular) refuse
//   with no DOM write, even for rect-like local attributes (invisible edit).
// - Same-value inputs return false with no DOM write (no empty Undo).
// - rect/image/ellipse/circle/text stay LOCAL attribute editors (existing
//   local input preserved); path/g/line/polygon/... are WORLD-bounds editors
//   (vectorObjectGeometry returns world bounds, like the group unit).
// - Path/g X/Y prepend a parent-space translate mapped through the ancestor
//   inverse (exact under any invertible ancestor/own transform); W/H prepend
//   a scale-about-top-left and explicitly refuse zero spans, non-positive
//   targets and skew/rotated ancestors. addTranslate/addScale (delta APIs for
//   duplicate/paste/centering) are untouched.
// - setVectorRotation is absolute leaf-local, with the same singular and
//   same-value guards. addVectorFlip remains the fail-closed control.

import { describe, expect, it } from 'bun:test'
import {
  addVectorFlip,
  ancestorWorldMatrix,
  setVectorNumericAttribute,
  setVectorRotation,
  tryInvertVectorMatrix,
  vectorObjectBounds,
  vectorObjectGeometry,
  vectorObjectRotation,
  worldTransformMatrix,
} from '../src/features/costumes/vector-svg'

// Same StubElement shape as vector-singular-fallback-audit.test.ts
// (bun has no DOMParser).
class StubElement {
  nodeType = 1
  tagName: string
  children: StubElement[] = []
  parentElement: StubElement | null = null
  nodeName: string
  private attrs = new Map<string, string>()

  constructor(tag: string, attrs: Record<string, string> = {}) {
    this.tagName = tag
    this.nodeName = tag
    for (const [name, value] of Object.entries(attrs)) this.attrs.set(name, value)
  }

  getAttribute(name: string): string | null {
    return this.attrs.has(name) ? this.attrs.get(name)! : null
  }

  setAttribute(name: string, value: string) {
    this.attrs.set(name, String(value))
  }

  getAttributeNames(): string[] {
    return [...this.attrs.keys()]
  }
}

const asElement = (node: StubElement) => node as unknown as Element

function svgRoot(...kids: StubElement[]): StubElement {
  const svg = new StubElement('svg')
  for (const kid of kids) {
    kid.parentElement = svg
    svg.children.push(kid)
  }
  return svg
}

function group(transform: string, ...kids: StubElement[]): StubElement {
  const g = new StubElement('g', transform ? { transform } : {})
  for (const kid of kids) {
    kid.parentElement = g
    g.children.push(kid)
  }
  return g
}

function rect(attrs: Record<string, string> = {}): StubElement {
  return new StubElement('rect', attrs)
}

function snapshotLeaf(leaf: StubElement): string {
  return JSON.stringify({ attrs: [...(leaf as unknown as { attrs: Map<string, string> })['attrs'].entries()].sort() })
}

describe('sidebar numeric fail-closed (fixed behavior)', () => {
  it('context check: rect under scale(0) has a singular ancestor chain', () => {
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20' })
    const parent = group('scale(0)', leaf)
    svgRoot(parent)
    const ancestors = ancestorWorldMatrix(asElement(leaf))
    expect(ancestors).toBeDefined()
    expect(tryInvertVectorMatrix(ancestors!)).toBeNull()
    expect(tryInvertVectorMatrix(worldTransformMatrix(asElement(leaf))!)).toBeNull()
  })

  it('FIXED: rect under scale(0) refuses X/Y/W/H with no DOM write (boolean false)', () => {
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20', fill: '#ff0000' })
    const parent = group('scale(0)', leaf)
    svgRoot(parent)
    const before = snapshotLeaf(leaf)
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(false)
    expect(setVectorNumericAttribute(asElement(leaf), 'y', 60)).toBe(false)
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 120)).toBe(false)
    expect(setVectorNumericAttribute(asElement(leaf), 'height', 80)).toBe(false)
    expect(snapshotLeaf(leaf)).toBe(before)
    expect(leaf.getAttribute('x')).toBe('10')
    expect(leaf.getAttribute('y')).toBe('10')
  })

  it('FIXED: rect absolute + idempotent + same-value no-op on clean artwork', () => {
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20' })
    const sibling = rect({ x: '200', y: '200', width: '30', height: '30' })
    svgRoot(leaf, sibling)
    const siblingBefore = snapshotLeaf(sibling)
    // Absolute set in displayed (local) coordinates.
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(true)
    expect(leaf.getAttribute('x')).toBe('50')
    // Re-input is idempotent: same value refuses with no DOM write.
    const afterFirst = snapshotLeaf(leaf)
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(false)
    expect(snapshotLeaf(leaf)).toBe(afterFirst)
    // Sibling and selection-adjacent DOM untouched.
    expect(snapshotLeaf(sibling)).toBe(siblingBefore)
    // Width absolute + idempotent.
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 120)).toBe(true)
    expect(leaf.getAttribute('width')).toBe('120')
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 120)).toBe(false)
  })

  it('FIXED: path under scale(0) refuses with no transform write', () => {
    const leaf = new StubElement('path', { d: 'M 60 10 L 100 10 L 100 50 L 60 50 Z' })
    const parent = group('scale(0)', leaf)
    svgRoot(parent)
    const before = leaf.getAttribute('transform')
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(false)
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 120)).toBe(false)
    expect(leaf.getAttribute('transform')).toBe(before)
  })

  it('FIXED: path X/W are absolute world-bounds edits + idempotent re-input', () => {
    const leaf = new StubElement('path', { d: 'M 60 10 L 100 10 L 100 50 L 60 50 Z' })
    svgRoot(leaf)
    // Displayed geometry is now world bounds (was {} + 0/0/100/100 fallbacks).
    expect(vectorObjectGeometry(asElement(leaf))).toMatchObject({ x: 60, y: 10, width: 40, height: 40 })
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(true)
    const afterX = vectorObjectBounds(asElement(leaf))
    expect(afterX.x).toBeCloseTo(50, 9)
    expect(afterX.y).toBeCloseTo(10, 9)
    // Same value twice never accumulates: second write refuses.
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 50)).toBe(false)
    expect(vectorObjectBounds(asElement(leaf)).x).toBeCloseTo(50, 9)
    // Width absolute + idempotent, position preserved.
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 80)).toBe(true)
    const afterW = vectorObjectBounds(asElement(leaf))
    expect(afterW.width).toBeCloseTo(80, 9)
    expect(afterW.x).toBeCloseTo(50, 9)
    expect(setVectorNumericAttribute(asElement(leaf), 'width', 80)).toBe(false)
  })

  it('FIXED: group X is absolute world-absolute + idempotent; skewed W/H explicitly no-op', () => {
    const inner = rect({ x: '10', y: '10', width: '20', height: '20' })
    const unit = group('', inner)
    svgRoot(unit)
    expect(setVectorNumericAttribute(asElement(unit), 'x', 50)).toBe(true)
    expect(vectorObjectBounds(asElement(unit)).x).toBeCloseTo(50, 9)
    expect(setVectorNumericAttribute(asElement(unit), 'x', 50)).toBe(false)
    // Skewed ancestor: X still maps exactly, W/H refuse (AABB not a scale).
    const skewedLeaf = new StubElement('path', { d: 'M 60 10 L 100 10 L 100 50 L 60 50 Z' })
    const skewedParent = group('skewX(20)', skewedLeaf)
    svgRoot(skewedParent)
    expect(setVectorNumericAttribute(asElement(skewedLeaf), 'x', 50)).toBe(true)
    expect(setVectorNumericAttribute(asElement(skewedLeaf), 'x', 50)).toBe(false)
    const skewedBefore = skewedLeaf.getAttribute('transform')
    expect(setVectorNumericAttribute(asElement(skewedLeaf), 'width', 80)).toBe(false)
    expect(skewedLeaf.getAttribute('transform')).toBe(skewedBefore)
    // Non-uniform scale ancestor stays editable for both axes (world width
    // here starts at 80 = 40 * 2, so target a different width).
    const scaledLeaf = new StubElement('path', { d: 'M 60 10 L 100 10 L 100 50 L 60 50 Z' })
    const scaledParent = group('scale(2 3)', scaledLeaf)
    svgRoot(scaledParent)
    expect(setVectorNumericAttribute(asElement(scaledLeaf), 'x', 50)).toBe(true)
    expect(setVectorNumericAttribute(asElement(scaledLeaf), 'width', 160)).toBe(true)
    expect(vectorObjectBounds(asElement(scaledLeaf)).width).toBeCloseTo(160, 9)
    expect(setVectorNumericAttribute(asElement(scaledLeaf), 'width', 160)).toBe(false)
  })

  it('FIXED: rotation under scale(0) refuses; clean rotation is absolute + idempotent', () => {
    const collapsed = rect({ x: '10', y: '10', width: '20', height: '20' })
    const parent = group('scale(0)', collapsed)
    svgRoot(parent)
    expect(setVectorRotation(asElement(collapsed), 45)).toBe(false)
    expect(vectorObjectRotation(asElement(collapsed))).toBe(0)
    expect(collapsed.getAttribute('transform')).toBeNull()
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20' })
    svgRoot(leaf)
    expect(setVectorRotation(asElement(leaf), 45)).toBe(true)
    expect(vectorObjectRotation(asElement(leaf))).toBe(45)
    expect(setVectorRotation(asElement(leaf), 45)).toBe(false)
    expect(setVectorRotation(asElement(leaf), 90)).toBe(true)
    expect(vectorObjectRotation(asElement(leaf))).toBe(90)
  })

  it('CONTROL: addVectorFlip already refuses under a singular CTM (fail-closed pattern to copy)', () => {
    const collapsed = rect({ x: '10', y: '10', width: '20', height: '10' })
    svgRoot(collapsed)
    collapsed.setAttribute('transform', 'scale(0)')
    const beforeFlip = collapsed.getAttribute('transform')
    expect(addVectorFlip(asElement(collapsed), true)).toBe(false)
    expect(collapsed.getAttribute('transform')).toBe(beforeFlip)
  })

  it('FIXED: same-value sidebar write returns false with no DOM write (no empty Undo)', () => {
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20' })
    svgRoot(leaf)
    const before = snapshotLeaf(leaf)
    expect(setVectorNumericAttribute(asElement(leaf), 'x', 10)).toBe(false)
    expect(snapshotLeaf(leaf)).toBe(before)
  })

  it('FIXED: unsupported and degenerate inputs are explicit no-ops', () => {
    const text = new StubElement('text', { x: '5', y: '6' })
    svgRoot(text)
    expect(setVectorNumericAttribute(asElement(text), 'width', 120)).toBe(false)
    expect(setVectorNumericAttribute(asElement(text), 'height', 80)).toBe(false)
    expect(text.getAttribute('width')).toBeNull()
    // Clamp-aware idempotency: W=0 twice writes rx=1 once, then refuses.
    const ellipse = new StubElement('ellipse', { cx: '10', cy: '10', rx: '5', ry: '5' })
    svgRoot(ellipse)
    expect(setVectorNumericAttribute(asElement(ellipse), 'width', 0)).toBe(true)
    expect(ellipse.getAttribute('rx')).toBe('1')
    expect(setVectorNumericAttribute(asElement(ellipse), 'width', 0)).toBe(false)
    // Zero-span path W/H cannot scale: explicit no-op, X still works.
    const empty = new StubElement('path', { d: 'M 10 10 L 10 10' })
    svgRoot(empty)
    expect(setVectorNumericAttribute(asElement(empty), 'width', 80)).toBe(false)
    // Non-finite inputs never write.
    const leaf = rect({ x: '10', y: '10', width: '20', height: '20' })
    svgRoot(leaf)
    const before = snapshotLeaf(leaf)
    expect(setVectorNumericAttribute(asElement(leaf), 'x', NaN)).toBe(false)
    expect(setVectorNumericAttribute(asElement(leaf), 'width', Infinity)).toBe(false)
    expect(snapshotLeaf(leaf)).toBe(before)
  })
})
