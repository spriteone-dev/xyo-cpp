const NAPI_TARGETS = {
  'linux-x64': '@spriteone-dev/xyo-fmt-linux-x64-gnu/xyo_fmt.node',
  'darwin-arm64': '@spriteone-dev/xyo-fmt-darwin-arm64/xyo_fmt.node',
  'darwin-x64': '@spriteone-dev/xyo-fmt-darwin-x64/xyo_fmt.node',
  'win32-x64': '@spriteone-dev/xyo-fmt-win32-x64/xyo_fmt.node',
};

const DEFAULT_OPTIONS = {
  mode: 'columns',
  gridSize: 40,
  columnGap: 64,
  rowGap: 48,
  startX: 40,
  startY: 40,
  columnOverlapTolerance: 20,
  deleteOrphans: false,
  deleteUnusedProcedures: false,
  shiftAttachedComments: true,
  alignFloatingComments: false,
  compress: true,
  compressLevel: 6,
};

let nativeAddon = null;
let nativeChecked = false;
let wasmModule = null;
let wasmPromise = null;

const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder();

function isNodeRuntime() {
  return typeof process !== 'undefined' && Boolean(process.versions?.node);
}

async function tryLoadNative() {
  if (nativeChecked) return nativeAddon;
  nativeChecked = true;
  if (!isNodeRuntime()) return null;
  if (process.env.XYO_FMT_BACKEND === 'wasm') return null;

  const key = `${process.platform}-${process.arch}`;
  const spec = process.env.XYO_FMT_NAPI_PATH || NAPI_TARGETS[key];
  if (!spec) return null;

  try {
    const { createRequire } = await import('node:module');
    const req = createRequire(import.meta.url);
    nativeAddon = req(spec);
    return nativeAddon;
  } catch {
    return null;
  }
}

async function loadWasm(wasmOptions) {
  if (wasmModule) return wasmModule;
  if (!wasmPromise) {
    wasmPromise = (async () => {
      const mod = await import('./wasm/xyo_fmt_wasm.mjs');
      const factory = mod.default || mod.createXyoFmtWasm;
      wasmModule = await factory(wasmOptions);
      return wasmModule;
    })();
  }
  return wasmPromise;
}

function encodeMode(mode) {
  if (mode === 'single-column' || mode === 'SingleColumn') return 1;
  if (mode === 'by-category' || mode === 'ByCategory') return 2;
  return 0;
}

function applyWasmOptions(mod, options = {}) {
  const o = { ...DEFAULT_OPTIONS, ...options };
  mod._xyo_fmt_set_options(
    encodeMode(o.mode),
    o.gridSize,
    o.columnGap,
    o.rowGap,
    o.startX,
    o.startY,
    o.columnOverlapTolerance,
    o.deleteOrphans ? 1 : 0,
    o.deleteUnusedProcedures ? 1 : 0,
    o.shiftAttachedComments ? 1 : 0,
    o.alignFloatingComments ? 1 : 0,
    o.compress ? 1 : 0,
    o.compressLevel
  );
}

function readWasmString(mod, ptr, len) {
  if (!len) return '';
  return textDecoder.decode(mod.HEAPU8.subarray(ptr, ptr + len));
}

function readWasmBytes(mod, ptr, len) {
  if (!len) return new Uint8Array(0);
  return mod.HEAPU8.slice(ptr, ptr + len);
}

function runWasmFormatJson(mod, jsonText, options) {
  applyWasmOptions(mod, options);
  const bytes = textEncoder.encode(jsonText);
  const ptr = mod._xyo_fmt_alloc(bytes.length);
  try {
    mod.HEAPU8.set(bytes, ptr);
    mod._xyo_fmt_format_json(ptr, bytes.length);
  } finally {
    mod._xyo_fmt_free(ptr);
  }

  const ok = mod._xyo_fmt_result_ok() !== 0;
  const error = readWasmString(
    mod,
    mod._xyo_fmt_result_error_ptr(),
    mod._xyo_fmt_result_error_len()
  );
  const json = readWasmString(
    mod,
    mod._xyo_fmt_result_data_ptr(),
    mod._xyo_fmt_result_data_len()
  );
  const statsRaw = readWasmString(
    mod,
    mod._xyo_fmt_result_stats_ptr(),
    mod._xyo_fmt_result_stats_len()
  );
  return {
    ok,
    error,
    json,
    stats: statsRaw ? JSON.parse(statsRaw) : null,
  };
}

function runWasmFormatSb3(mod, data, options) {
  applyWasmOptions(mod, options);
  const input = data instanceof Uint8Array ? data : new Uint8Array(data);
  const ptr = mod._xyo_fmt_alloc(input.length);
  try {
    mod.HEAPU8.set(input, ptr);
    mod._xyo_fmt_format_sb3(ptr, input.length);
  } finally {
    mod._xyo_fmt_free(ptr);
  }

  const ok = mod._xyo_fmt_result_ok() !== 0;
  const error = readWasmString(
    mod,
    mod._xyo_fmt_result_error_ptr(),
    mod._xyo_fmt_result_error_len()
  );
  const outBytes = readWasmBytes(
    mod,
    mod._xyo_fmt_result_data_ptr(),
    mod._xyo_fmt_result_data_len()
  );
  const statsRaw = readWasmString(
    mod,
    mod._xyo_fmt_result_stats_ptr(),
    mod._xyo_fmt_result_stats_len()
  );
  return {
    ok,
    error,
    data: outBytes,
    stats: statsRaw ? JSON.parse(statsRaw) : null,
  };
}

/**
 * Initialize the formatter backend (prefers N-API in Node.js, falls back to WASM).
 */
export async function init(options = {}) {
  const prefer = options.backend || 'auto';
  if (prefer !== 'wasm') {
    const addon = await tryLoadNative();
    if (addon) return 'napi';
    if (prefer === 'napi') {
      throw new Error('Native N-API addon for @spriteone-dev/xyo-fmt is not available on this platform.');
    }
  }
  await loadWasm(options.wasm);
  return 'wasm';
}

export function getBackend() {
  if (nativeAddon) return 'napi';
  if (wasmModule) return 'wasm';
  return 'uninitialized';
}

export async function formatProjectJson(jsonText, options) {
  const backend = getBackend();
  if (backend === 'uninitialized') {
    await init();
  }
  if (nativeAddon) {
    return nativeAddon.formatProjectJson(jsonText, options);
  }
  return runWasmFormatJson(wasmModule, jsonText, options);
}

export async function formatSb3(data, options) {
  const backend = getBackend();
  if (backend === 'uninitialized') {
    await init();
  }
  if (nativeAddon) {
    return nativeAddon.formatSb3(data, options);
  }
  return runWasmFormatSb3(wasmModule, data, options);
}
