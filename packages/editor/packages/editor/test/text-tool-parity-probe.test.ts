import { describe, expect, it } from 'bun:test'
import {
  BITMAP_TEXT_LINE_HEIGHT,
  BITMAP_TEXT_MAX_CHARS,
  BITMAP_TEXT_MAX_FONT_SIZE,
  BITMAP_TEXT_MIN_FONT_SIZE,
  clampBitmapTextFontSize,
  isBitmapTextEmpty,
  resolveBitmapTextFont,
  splitBitmapTextLines,
} from '../src/features/costumes/bitmap-text'
import {
  VECTOR_TEXT_DEFAULT_FONT_FAMILY,
  VECTOR_TEXT_DEFAULT_FONT_SIZE,
  VECTOR_TEXT_FONT_OPTIONS,
  VECTOR_TEXT_MAX_CHARS,
  VECTOR_TEXT_MAX_FONT_SIZE,
  VECTOR_TEXT_MAX_LINES,
  VECTOR_TEXT_MIN_FONT_SIZE,
  clampVectorTextFontSize,
  isVectorTextEmpty,
  normalizeVectorTextFontFamily,
  resolveVectorTextCommit,
  splitVectorTextLines,
  vectorTextLineHeight,
} from '../src/features/costumes/vector-text'
import { hasScratchReference } from './scratch-reference'

const hasRef = hasScratchReference()

/**
 * Static parity probe: scratch-paint text tool vs the current inline text.
 *
 * New dedicated test only (no product code is touched). It locks the current
 * observable facts and cites the reference side by reading the vendored
 * scratch-paint sources under `.tmp/scratch-editor`. Anything asserted here
 * passed by inspection; browser behavior is covered separately by
 * `text-tool-parity-probe.browser.test.ts`. Items that could not be executed
 * are reported as unconfirmed in the final write-up, never as passing.
 */
const scratchRoot = new URL(
  '../../../.tmp/scratch-editor/packages/scratch-paint/src/',
  import.meta.url,
)

async function readScratch(relative: string) {
  return Bun.file(new URL(relative, scratchRoot)).text()
}

describe('text-tool parity probe (static)', () => {
  it.skipIf(!hasRef)('locks the scratch-paint font shortlist (reference)', async () => {
    const fontsSource = await readScratch('lib/fonts.js')
    // Reference: 9 entries incl. Scratch-hosted webfonts + CJK stacks.
    for (const name of [
      'SANS_SERIF',
      'SERIF',
      'HANDWRITING',
      'MARKER',
      'CURLY',
      'PIXEL',
      'CHINESE',
      'JAPANESE',
      'KOREAN',
    ]) {
      expect(fontsSource).toContain(name)
    }
    expect(fontsSource).toContain('Hiragino Kaku Gothic')
  })

  it('locks the font shortlist on the unified toolbar', () => {
    // Unified toolbar: 9 reference literals + 5 pre-existing system stacks.
    expect(VECTOR_TEXT_FONT_OPTIONS).toHaveLength(14)
    expect(VECTOR_TEXT_FONT_OPTIONS.slice(0, 9).map((option) => option.label)).toEqual([
      'Sans Serif',
      'Serif',
      'Handwriting',
      'Marker',
      'Curly',
      'Pixel',
      '中文',
      '日本語',
      '한국어',
    ])
    expect(VECTOR_TEXT_FONT_OPTIONS.map((option) => option.value).join('\n')).toContain('Hiragino')
    // The 5 system additions are kept (no regression).
    expect(VECTOR_TEXT_FONT_OPTIONS.slice(9).map((option) => option.value)).toEqual([
      'Arial, sans-serif',
      'Georgia, serif',
      '"Courier New", monospace',
      '"Comic Sans MS", "Chalkboard SE", sans-serif',
      '"Arial Narrow", Arial, sans-serif',
    ])
    expect(VECTOR_TEXT_DEFAULT_FONT_FAMILY).toBe('Sans Serif')
  })

  it.skipIf(!hasRef)('locks initial values in scratch-paint text-tool (reference)', async () => {
    const textTool = await readScratch('helper/tools/text-tool.js')
    // Reference hard-codes new-text geometry in the click handler.
    expect(textTool).toContain('fontSize: 40')
    expect(textTool).toContain('leading: 46.15')
    expect(textTool).toContain('TEXT_PADDING')
    expect(textTool).toContain('TYPING_TIMEOUT_MILLIS')
  })

  it('locks initial values and size ranges', () => {
    // Unified defaults: Sans Serif at 40 (reference PointText default).
    expect(VECTOR_TEXT_DEFAULT_FONT_SIZE).toBe(40)
    expect(VECTOR_TEXT_MIN_FONT_SIZE).toBe(8)
    expect(VECTOR_TEXT_MAX_FONT_SIZE).toBe(144)
    expect(VECTOR_TEXT_MAX_LINES).toBe(30)
    expect(VECTOR_TEXT_MAX_CHARS).toBe(500)
    expect(BITMAP_TEXT_MIN_FONT_SIZE).toBe(8)
    expect(BITMAP_TEXT_MAX_FONT_SIZE).toBe(200)
    expect(BITMAP_TEXT_MAX_CHARS).toBe(500)
    // Both modes fall back to 40 when the toolbar value is not finite.
    expect(clampBitmapTextFontSize(Number.NaN)).toBe(40)
    expect(clampVectorTextFontSize(Number.NaN)).toBe(40)
    expect(resolveBitmapTextFont(24, 'Sans Serif')).toBe('24px Sans Serif')
  })

  it('locks line-height and newline normalization differences', () => {
    // Reference: leading 46.15 / fontSize 40 ~= 1.15375 for both the Paper
    // item and the HTML textarea. Vector matches it, and bitmap raster now
    // matches it too (text-tool.js uses the same PointText leading for both
    // modes; Paper _draw advances each row by `leading`, bitmap commit
    // rasterizes that item).
    expect(vectorTextLineHeight(40)).toBeCloseTo(46.15, 10)
    expect(vectorTextLineHeight(24)).toBeCloseTo(24 * (46.15 / 40), 10)
    expect(BITMAP_TEXT_LINE_HEIGHT).toBeCloseTo(46.15 / 40, 12)
    expect(46.15 / 40).toBeCloseTo(1.15375, 5)

    // Both sides normalize CRLF/CR to LF; current additionally caps lines
    // and chars (scratch-paint has no equivalent cap in text-tool.js).
    expect(splitVectorTextLines('a\r\nb\rc')).toEqual(['a', 'b', 'c'])
    expect(splitBitmapTextLines('a\r\nb')).toEqual(['a', 'b'])
    expect(splitVectorTextLines(Array(40).fill('x').join('\n'))).toHaveLength(30)
    expect(isVectorTextEmpty('  \n ')).toBe(true)
    expect(isBitmapTextEmpty('  ')).toBe(true)
  })

  it.skipIf(!hasRef)('documents the Escape-key layering in scratch-paint (reference)', async () => {
    const textTool = await readScratch('helper/tools/text-tool.js')
    // Reference compares against Paper-normalized 'escape': paper-core's
    // getKey() hyphenates multi-char keys, so DOM 'Escape' arrives as
    // 'escape' on the Paper tool. Verified by reading
    // packages/editor/node_modules/paper/dist/paper-core.js getKey().
    expect(textTool).toContain("event.key === 'escape'")
    // Reference Escape ends editing and keeps the text (endTextEdit saves an
    // undo snapshot); it does not delete the draft.
    expect(textTool).toContain('endTextEdit()')
  })

  it('documents the Escape-key layering on the DOM overlay', async () => {
    // Current listens on the DOM textarea and compares 'Escape' (correct at
    // the DOM layer) and commits the draft. Same visible outcome (text kept),
    // different layer and different history path (one capture per commit).
    const overlay = await Bun.file(
      new URL('../src/features/CostumeEditor/BitmapEditor.svelte', import.meta.url),
    ).text()
    expect(overlay).toContain("event.key === 'Escape'")
  })

  it.skipIf(!hasRef)('documents that scratch-paint has no IME composition guard (reference)', async () => {
    const textTool = await readScratch('helper/tools/text-tool.js')
    expect(textTool).not.toContain('isComposing')
    expect(textTool).not.toContain('composition')
  })

  it('documents the IME composition guard', async () => {
    const overlay = await Bun.file(
      new URL('../src/features/CostumeEditor/BitmapEditor.svelte', import.meta.url),
    ).text()
    // handleInlineTextKeydown defers to the IME while composing (Henkan
    // mid-conversion Escape/Enter): isComposing + compositionstart/end window
    // + legacy keyCode 229. The browser probe dispatches such events.
    // Reference scratch-paint still has no guard (gap documented, not copied).
    expect(overlay).toContain('isComposing')
    expect(overlay).toContain('shouldDeferInlineTextKeyToIme')
    expect(overlay).toContain('oncompositionstart')
    expect(overlay).toContain('oncompositionend')
    expect(overlay).toContain('inlineTextComposing')
    const helper = await Bun.file(
      new URL('../src/features/costumes/inline-text-ime.ts', import.meta.url),
    ).text()
    expect(helper).toContain('shouldDeferInlineTextKeyToIme')
    expect(helper).toContain('229')
  })

  it.skipIf(!hasRef)('documents outside-click commit in scratch-paint (reference)', async () => {
    const textTool = await readScratch('helper/tools/text-tool.js')
    // Reference: clicking away from the item ends the current mode
    // (endTextEdit / endSelect + commitText for bitmap).
    expect(textTool).toContain('We clicked away from the item, so end the current mode')
  })

  it('documents outside-click / focus-change commit parity', async () => {
    const overlay = await Bun.file(
      new URL('../src/features/CostumeEditor/BitmapEditor.svelte', import.meta.url),
    ).text()
    // Current: any canvas pointerdown outside [data-inline-text-editor]
    // commits the pending draft before starting a new gesture.
    expect(overlay).toContain('data-inline-text-editor')
    expect(overlay).toContain('void commitInlineText()')
  })

  it.skipIf(!hasRef)('documents RTL justification in scratch-paint (reference)', async () => {
    const textTool = await readScratch('helper/tools/text-tool.js')
    expect(textTool).toContain('setRtl')
    expect(textTool).toContain('justification')
  })

  it('documents RTL handling: current right anchor', async () => {
    const overlay = await Bun.file(
      new URL('../src/features/CostumeEditor/BitmapEditor.svelte', import.meta.url),
    ).text()
    // No Paper-style setRtl/justification API on the DOM overlay (SVG
    // attributes + dir=auto instead), but the editor is direction-aware:
    // drafts resolve via content first-strong or the document direction.
    expect(overlay).not.toContain('setRtl')
    expect(overlay).toContain('resolveTextBaseDirection')
    expect(overlay).toContain('dir="auto"')
    // LTR keeps the centered overlay; RTL anchors the right edge at the click
    // and grows left, mirroring the reference RTL textarea growth.
    expect(overlay).toContain('-translate-x-1/2')
    expect(overlay).toContain('-translate-x-full')
    expect(overlay).toContain('resolveBitmapTextCommitPoint')
    const vector = await Bun.file(
      new URL('../src/features/costumes/vector-text.ts', import.meta.url),
    ).text()
    expect(vector).toContain('resolveTextBaseDirection')
    expect(vector).toContain('direction="rtl"')
  })

  it.skipIf(!hasRef)('documents the scaled-text divergence (reference flag has no reader)', async () => {
    const scaleTool = await readScratch('helper/selection-tools/scale-tool.js')
    expect(scaleTool).toContain('wasScaled')
    // No consumer of `wasScaled` exists in the vendored scratch-paint src, so
    // the intended post-scale font-size recalculation is unconfirmed; the
    // reference visually scales the Paper group like the current SVG-transform
    // scaling does. The current re-edit path keeps font-size as an attribute
    // and preserves `transform` untouched (proven in the browser probe).
    const grep = await readScratch('helper/group.js')
    expect(grep).not.toContain('wasScaled')
  })

  it('locks commit-kind decisions used by history (one entry per confirm)', () => {
    expect(resolveVectorTextCommit(undefined, '   \n ')).toBe('noop')
    expect(resolveVectorTextCommit(undefined, 'hi')).toBe('insert')
    expect(resolveVectorTextCommit('hi', 'hi')).toBe('noop')
    expect(resolveVectorTextCommit('hi', 'bye')).toBe('update')
    expect(resolveVectorTextCommit('hi', '')).toBe('delete')
    // normalizeVectorTextFontFamily keeps arbitrary stacks (capped) instead
    // of rejecting unknown Scratch fonts.
    expect(normalizeVectorTextFontFamily('')).toBe(VECTOR_TEXT_DEFAULT_FONT_FAMILY)
    expect(normalizeVectorTextFontFamily('Sans Serif')).toBe('Sans Serif')
  })
})
