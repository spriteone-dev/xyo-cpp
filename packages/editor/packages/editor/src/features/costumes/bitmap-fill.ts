// Pure bitmap fill helpers ported from scratch-paint
// (`src/helper/bitmap.js` `matchesColor_`/`colorPixel_`/`floodFillInternal_`/
// `floodFill`/`floodFillAll` + `src/helper/bit-tools/fill-tool.js` click/shift-click dispatch).
//
// Comparison with scratch-paint:
// - Match rule is identical: strict per-channel RGBA equality (`===` on R/G/B/A,
//   no tolerance, no premultiplication). Anti-aliased fringes therefore stop the
//   fill exactly like upstream. In particular there is no `colorDistance`
//   threshold: near-identical colors such as `[254, 255, 255, 255]` never match
//   `[255, 255, 255, 255]`.
// - The full alpha channel participates in both matching and painting. The fill
//   color is written verbatim (after Uint8 clamping, see below); alpha is never
//   forced to 255.
// - Connected fill uses the same scanline loop: walk up to the top of the run,
//   paint downwards, and push each contiguous left/right neighbour run once
//   (`lastLeftMatchedColor` / `lastRightMatchedColor`). Shift-click uses the same
//   whole-canvas exact-match sweep as `floodFillAll`.
// - Differences are deliberate so this module stays pure and DOM-free:
//   scratch-paint reads/writes via `CanvasRenderingContext2D.getImageData` /
//   `putImageData` and resolves CSS strings via `fillStyleToColor_` (a 1x1 canvas).
//   Here callers pass RGBA tuples directly and every function takes/returns a
//   `{ width, height, data }` image without mutating its input, so `bun test` can
//   exercise it without a canvas. Out-of-bounds (or non-finite) seeds are a
//   `changed: false` no-op (scratch-paint would sample outside the canvas instead).
// - Fill colors are normalized with the same result `fillStyleToColor_` would
//   produce: each channel is rounded and clamped to an integer 0-255 before the
//   no-op comparison and before painting, so fractional or out-of-range inputs
//   behave like their canvas equivalent.
// - Gradient fills reuse the same regions: `floodFillMaskBitmap` /
//   `floodFillAllMaskBitmap` below derive a 1-byte-per-pixel mask from the exact
//   same match rule (by replaying the solid fill with a sentinel color that is
//   guaranteed to differ from the seed and diffing the result), so the masked
//   region is identical to what the solid fill would paint. Callers render the
//   selected gradient onto an offscreen canvas sized to the mask's tight bounds
//   and keep it only where the mask is set (`destination-in` composite) before
//   drawing it back, mirroring the mask-then-composite approach without any
//   DOM dependency in this module.
// - Performance: the hot loops avoid per-pixel function calls and per-pixel
//   `[x, y]` tuple allocations (flat numeric stack, row-relative indexing, and a
//   single strided pass for the global sweep), giving linear-time fills with
//   O(pending runs) extra memory instead of O(pixels).

export type BitmapFillRGBA = readonly [r: number, g: number, b: number, a: number];

export type BitmapFillImage = {
  width: number;
  height: number;
  data: Uint8ClampedArray;
};

export type BitmapFillResult = {
  /** New image; the input image is never mutated. */
  image: BitmapFillImage;
  /** False when nothing was painted (out of bounds, empty image, or no-op color). */
  changed: boolean;
  /** Number of pixels repainted with the new color. */
  filledCount: number;
};

export type BitmapFillMaskBounds = {
  x: number;
  y: number;
  width: number;
  height: number;
};

export type BitmapFillMaskResult = {
  width: number;
  height: number;
  /**
   * One byte per pixel (`1` = belongs to the fill region, `0` = untouched),
   * row-major. Empty when the image itself is unusable.
   */
  mask: Uint8Array;
  /** False when the region is empty (out of bounds or empty image). */
  changed: boolean;
  /** Number of `1` bytes in `mask`. */
  filledCount: number;
  /** The seed pixel color the region was matched against, if any. */
  seedColor: [r: number, g: number, b: number, a: number] | undefined;
  /** Tight bounds of the `1` bytes, if any. */
  bounds: BitmapFillMaskBounds | undefined;
};

function isUsableImage(image: BitmapFillImage): boolean {
  return (
    Number.isInteger(image.width) &&
    Number.isInteger(image.height) &&
    image.width > 0 &&
    image.height > 0 &&
    image.data instanceof Uint8ClampedArray &&
    image.data.length === image.width * image.height * 4
  );
}

export function bitmapColorsEqual(a: BitmapFillRGBA, b: BitmapFillRGBA): boolean {
  return a[0] === b[0] && a[1] === b[1] && a[2] === b[2] && a[3] === b[3];
}

/** Round + clamp one channel the way `Uint8ClampedArray` (and canvas) stores it. */
function clampChannel(value: number): number {
  const rounded = Math.round(value);
  if (rounded < 0) return 0;
  if (rounded > 255) return 255;
  return rounded;
}

/**
 * Normalize a caller-supplied color to the integer tuple the canvas would hold,
 * mirroring scratch-paint `fillStyleToColor_` (which always yields 0-255 ints).
 * Normalizing before the no-op check keeps e.g. alpha `300` from looking like a
 * different color than the `255` it paints as.
 */
function normalizeColor(color: BitmapFillRGBA): [r: number, g: number, b: number, a: number] {
  return [clampChannel(color[0]), clampChannel(color[1]), clampChannel(color[2]), clampChannel(color[3])];
}

function readPixel(data: Uint8ClampedArray, index: number): BitmapFillRGBA {
  return [data[index]!, data[index + 1]!, data[index + 2]!, data[index + 3]!];
}

/** Sample one pixel; returns `undefined` when `(x, y)` is outside the image. */
export function getBitmapPixel(image: BitmapFillImage, x: number, y: number): BitmapFillRGBA | undefined {
  if (!isUsableImage(image)) return undefined;
  const ix = Math.trunc(x);
  const iy = Math.trunc(y);
  if (!Number.isFinite(ix) || !Number.isFinite(iy)) return undefined;
  if (ix < 0 || iy < 0 || ix >= image.width || iy >= image.height) return undefined;
  return readPixel(image.data, (iy * image.width + ix) * 4);
}

function noChange(image: BitmapFillImage): BitmapFillResult {
  return { image, changed: false, filledCount: 0 };
}

/**
 * Connected (4-way) flood fill from the seed pixel.
 * Normal click in scratch-paint's fill tool (`fill-tool.js` without Shift).
 *
 * Runs in linear time: every pixel is painted at most once (painted pixels no
 * longer match `oldColor` because old and new colors differ), and each
 * contiguous vertical run pushes each neighbour column at most once, exactly
 * like `floodFillInternal_`. The stack is a flat number list (`x0, y0, ...`)
 * so pending runs cost two numbers instead of a per-run tuple allocation, and
 * the inner loop indexes the row directly instead of recomputing
 * `(y * width + x) * 4` per channel access.
 */
export function floodFillBitmap(
  image: BitmapFillImage,
  startX: number,
  startY: number,
  newColor: BitmapFillRGBA,
): BitmapFillResult {
  if (!isUsableImage(image)) return noChange(image);
  const x = Math.trunc(startX);
  const y = Math.trunc(startY);
  if (!Number.isFinite(x) || !Number.isFinite(y)) return noChange(image);
  if (x < 0 || y < 0 || x >= image.width || y >= image.height) return noChange(image);

  const { width, height } = image;
  const seedIndex = (y * width + x) * 4;
  const oldR = image.data[seedIndex]!;
  const oldG = image.data[seedIndex + 1]!;
  const oldB = image.data[seedIndex + 2]!;
  const oldA = image.data[seedIndex + 3]!;
  const [newR, newG, newB, newA] = normalizeColor(newColor);
  if (oldR === newR && oldG === newG && oldB === newB && oldA === newA) return noChange(image);

  const data = new Uint8ClampedArray(image.data);
  const u32 = new Uint32Array(data.buffer, data.byteOffset, width * height);
  const oldWord = u32[y * width + x]!;
  // Pack newColor in the same endianness as Uint32Array by writing 1 pixel via a tiny view or shift
  data[seedIndex] = newR;
  data[seedIndex + 1] = newG;
  data[seedIndex + 2] = newB;
  data[seedIndex + 3] = newA;
  const newWord = u32[y * width + x]!;
  u32[y * width + x] = oldWord;

  // Horizontal scanline flood fill (cache-friendly row-major spans)
  const stack: number[] = [x, y];
  let filledCount = 0;
  while (stack.length > 0) {
    const sy = stack.pop()!;
    const sx = stack.pop()!;
    const rowBase = sy * width;
    if (u32[rowBase + sx] !== oldWord) continue;

    let left = sx;
    while (left > 0 && u32[rowBase + left - 1] === oldWord) left -= 1;
    let right = sx;
    while (right + 1 < width && u32[rowBase + right + 1] === oldWord) right += 1;

    for (let col = left; col <= right; col += 1) {
      u32[rowBase + col] = newWord;
    }
    filledCount += right - left + 1;

    if (sy > 0) {
      const aboveBase = rowBase - width;
      let inRun = false;
      for (let col = left; col <= right; col += 1) {
        if (u32[aboveBase + col] === oldWord) {
          if (!inRun) {
            stack.push(col, sy - 1);
            inRun = true;
          }
        } else {
          inRun = false;
        }
      }
    }
    if (sy + 1 < height) {
      const belowBase = rowBase + width;
      let inRun = false;
      for (let col = left; col <= right; col += 1) {
        if (u32[belowBase + col] === oldWord) {
          if (!inRun) {
            stack.push(col, sy + 1);
            inRun = true;
          }
        } else {
          inRun = false;
        }
      }
    }
  }
  if (filledCount === 0) return noChange(image);
  return { image: { width, height, data }, changed: true, filledCount };
}

/**
 * Global exact-match replacement of the seed pixel's color.
 * Shift-click in scratch-paint's fill tool (`floodFillAll`).
 */
export function floodFillAllBitmap(
  image: BitmapFillImage,
  startX: number,
  startY: number,
  newColor: BitmapFillRGBA,
): BitmapFillResult {
  if (!isUsableImage(image)) return noChange(image);
  const x = Math.trunc(startX);
  const y = Math.trunc(startY);
  if (!Number.isFinite(x) || !Number.isFinite(y)) return noChange(image);
  if (x < 0 || y < 0 || x >= image.width || y >= image.height) return noChange(image);

  const { width, height } = image;
  const seedIndex = (y * width + x) * 4;
  const oldR = image.data[seedIndex]!;
  const oldG = image.data[seedIndex + 1]!;
  const oldB = image.data[seedIndex + 2]!;
  const oldA = image.data[seedIndex + 3]!;
  const [newR, newG, newB, newA] = normalizeColor(newColor);
  if (oldR === newR && oldG === newG && oldB === newB && oldA === newA) return noChange(image);

  const data = new Uint8ClampedArray(image.data);
  const totalPixels = width * height;
  const u32 = new Uint32Array(data.buffer, data.byteOffset, totalPixels);
  const oldWord = u32[y * width + x]!;
  data[seedIndex] = newR;
  data[seedIndex + 1] = newG;
  data[seedIndex + 2] = newB;
  data[seedIndex + 3] = newA;
  const newWord = u32[y * width + x]!;
  u32[y * width + x] = oldWord;

  let filledCount = 0;
  for (let i = 0; i < totalPixels; i += 1) {
    if (u32[i] === oldWord) {
      u32[i] = newWord;
      filledCount += 1;
    }
  }
  if (filledCount === 0) return noChange(image);
  return { image: { width, height, data }, changed: true, filledCount };
}

function emptyMask(): BitmapFillMaskResult {
  return { width: 0, height: 0, mask: new Uint8Array(0), changed: false, filledCount: 0, seedColor: undefined, bounds: undefined };
}

function maskNoChange(width: number, height: number): BitmapFillMaskResult {
  return { width, height, mask: new Uint8Array(width * height), changed: false, filledCount: 0, seedColor: undefined, bounds: undefined };
}

/**
 * Diff a repainted image against its source to build the fill mask.
 * Every pixel the solid fill changed becomes a `1` byte; everything else
 * stays `0`. The tight bounds of the set bits are tracked in the same pass
 * so callers can size gradients to the filled region.
 */
function maskFromRepainted(source: BitmapFillImage, repainted: BitmapFillImage): BitmapFillMaskResult {
  const { width, height } = source;
  const mask = new Uint8Array(width * height);
  const before = source.data;
  const after = repainted.data;
  let filledCount = 0;
  let minX = width;
  let minY = height;
  let maxX = -1;
  let maxY = -1;
  for (let y = 0; y < height; y += 1) {
    const rowBase = y * width;
    for (let x = 0; x < width; x += 1) {
      const byte = (rowBase + x) * 4;
      if (before[byte] !== after[byte] || before[byte + 1] !== after[byte + 1] || before[byte + 2] !== after[byte + 2] || before[byte + 3] !== after[byte + 3]) {
        mask[rowBase + x] = 1;
        filledCount += 1;
        if (x < minX) minX = x;
        if (x > maxX) maxX = x;
        if (y < minY) minY = y;
        if (y > maxY) maxY = y;
      }
    }
  }
  if (filledCount === 0) return maskNoChange(width, height);
  return {
    width,
    height,
    mask,
    changed: true,
    filledCount,
    seedColor: [before[(minY * width + minX) * 4]!, before[(minY * width + minX) * 4 + 1]!, before[(minY * width + minX) * 4 + 2]!, before[(minY * width + minX) * 4 + 3]!],
    bounds: { x: minX, y: minY, width: maxX - minX + 1, height: maxY - minY + 1 },
  };
}

/**
 * Read the seed pixel with the same truncation/out-of-bounds semantics as the
 * solid fills. Returns `undefined` when there is no seed to match against.
 */
function readSeedColor(image: BitmapFillImage, startX: number, startY: number): [r: number, g: number, b: number, a: number] | undefined {
  const x = Math.trunc(startX);
  const y = Math.trunc(startY);
  if (!Number.isFinite(x) || !Number.isFinite(y)) return undefined;
  if (x < 0 || y < 0 || x >= image.width || y >= image.height) return undefined;
  const index = (y * image.width + x) * 4;
  return [image.data[index]!, image.data[index + 1]!, image.data[index + 2]!, image.data[index + 3]!];
}

/**
 * Connected fill region as a mask: the same strict-RGBA 4-way region
 * `floodFillBitmap` would paint, but as `1` bytes instead of a new color.
 *
 * The region is derived by replaying the solid fill with a sentinel color
 * (seed red + 1 mod 256, which always differs from the seed) and diffing the
 * repainted image against the source. Because the scanline walk only depends
 * on the seed color — never on the replacement color, as long as it differs —
 * the mask is exactly the set of pixels the solid fill would repaint.
 * Callers composite their own paint (e.g. the selected gradient) through it.
 */
export function floodFillMaskBitmap(image: BitmapFillImage, startX: number, startY: number): BitmapFillMaskResult {
  if (!isUsableImage(image)) return emptyMask();
  const x = Math.trunc(startX);
  const y = Math.trunc(startY);
  if (!Number.isFinite(x) || !Number.isFinite(y)) return maskNoChange(image.width, image.height);
  if (x < 0 || y < 0 || x >= image.width || y >= image.height) return maskNoChange(image.width, image.height);

  const { width, height, data } = image;
  const seedIdx = (y * width + x) * 4;
  const seed: [number, number, number, number] = [data[seedIdx]!, data[seedIdx + 1]!, data[seedIdx + 2]!, data[seedIdx + 3]!];
  const totalPixels = width * height;
  const mask = new Uint8Array(totalPixels);
  const u32 = (data.byteOffset & 3) === 0
    ? new Uint32Array(data.buffer, data.byteOffset, totalPixels)
    : new Uint32Array(new Uint8ClampedArray(data).buffer, 0, totalPixels);
  const oldWord = u32[y * width + x]!;

  const stack: number[] = [x, y];
  let filledCount = 0;
  let minX = width;
  let minY = height;
  let maxX = -1;
  let maxY = -1;

  while (stack.length > 0) {
    const sy = stack.pop()!;
    const sx = stack.pop()!;
    const rowBase = sy * width;
    if (mask[rowBase + sx] !== 0 || u32[rowBase + sx] !== oldWord) continue;

    let left = sx;
    while (left > 0 && mask[rowBase + left - 1] === 0 && u32[rowBase + left - 1] === oldWord) left -= 1;
    let right = sx;
    while (right + 1 < width && mask[rowBase + right + 1] === 0 && u32[rowBase + right + 1] === oldWord) right += 1;

    mask.fill(1, rowBase + left, rowBase + right + 1);
    filledCount += right - left + 1;
    if (left < minX) minX = left;
    if (right > maxX) maxX = right;
    if (sy < minY) minY = sy;
    if (sy > maxY) maxY = sy;

    if (sy > 0) {
      const aboveBase = rowBase - width;
      let inRun = false;
      for (let col = left; col <= right; col += 1) {
        if (mask[aboveBase + col] === 0 && u32[aboveBase + col] === oldWord) {
          if (!inRun) {
            stack.push(col, sy - 1);
            inRun = true;
          }
        } else {
          inRun = false;
        }
      }
    }
    if (sy + 1 < height) {
      const belowBase = rowBase + width;
      let inRun = false;
      for (let col = left; col <= right; col += 1) {
        if (mask[belowBase + col] === 0 && u32[belowBase + col] === oldWord) {
          if (!inRun) {
            stack.push(col, sy + 1);
            inRun = true;
          }
        } else {
          inRun = false;
        }
      }
    }
  }
  if (filledCount === 0) return maskNoChange(width, height);
  return {
    width,
    height,
    mask,
    changed: true,
    filledCount,
    seedColor: seed,
    bounds: { x: minX, y: minY, width: maxX - minX + 1, height: maxY - minY + 1 },
  };
}

/**
 * Global exact-match region as a mask: the same whole-canvas replacement set
 * `floodFillAllBitmap` would paint (Shift-click), but as `1` bytes.
 */
export function floodFillAllMaskBitmap(image: BitmapFillImage, startX: number, startY: number): BitmapFillMaskResult {
  if (!isUsableImage(image)) return emptyMask();
  const x = Math.trunc(startX);
  const y = Math.trunc(startY);
  if (!Number.isFinite(x) || !Number.isFinite(y)) return maskNoChange(image.width, image.height);
  if (x < 0 || y < 0 || x >= image.width || y >= image.height) return maskNoChange(image.width, image.height);

  const { width, height, data } = image;
  const seedIdx = (y * width + x) * 4;
  const seed: [number, number, number, number] = [data[seedIdx]!, data[seedIdx + 1]!, data[seedIdx + 2]!, data[seedIdx + 3]!];
  const totalPixels = width * height;
  const mask = new Uint8Array(totalPixels);
  const u32 = (data.byteOffset & 3) === 0
    ? new Uint32Array(data.buffer, data.byteOffset, totalPixels)
    : new Uint32Array(new Uint8ClampedArray(data).buffer, 0, totalPixels);
  const oldWord = u32[y * width + x]!;

  let filledCount = 0;
  let minX = width;
  let minY = height;
  let maxX = -1;
  let maxY = -1;
  for (let row = 0; row < height; row += 1) {
    const rowBase = row * width;
    let rowHit = false;
    for (let col = 0; col < width; col += 1) {
      if (u32[rowBase + col] === oldWord) {
        mask[rowBase + col] = 1;
        filledCount += 1;
        rowHit = true;
        if (col < minX) minX = col;
        if (col > maxX) maxX = col;
      }
    }
    if (rowHit) {
      if (row < minY) minY = row;
      if (row > maxY) maxY = row;
    }
  }
  if (filledCount === 0) return maskNoChange(width, height);
  return {
    width,
    height,
    mask,
    changed: true,
    filledCount,
    seedColor: seed,
    bounds: { x: minX, y: minY, width: maxX - minX + 1, height: maxY - minY + 1 },
  };
}
