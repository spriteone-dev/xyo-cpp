const NAPI_TARGETS = {
  'linux-x64': '@spriteone-dev/xyo-optimizer-linux-x64-gnu/xyo_optimizer.node',
  'darwin-arm64': '@spriteone-dev/xyo-optimizer-darwin-arm64/xyo_optimizer.node',
  'darwin-x64': '@spriteone-dev/xyo-optimizer-darwin-x64/xyo_optimizer.node',
  'win32-x64': '@spriteone-dev/xyo-optimizer-win32-x64/xyo_optimizer.node',
};

const DEFAULT_REWRITE_OPTIONS = {
  warp: true,
  warpMinBlocks: 40,
  inlineTemps: true,
  inlineProcedures: false,
  unrollLoops: false,
  foldConstants: false,
  optimizeRecurrences: false,
  unrollLimit: 64,
  unrollBodyLimit: 64,
  unrollNonWarp: false,
  inlineLimitBlocks: 64,
  maxBlocks: 30000,
  minify: false,
  minifyAggressive: false,
};

const DEFAULT_OPTIMIZE_OPTIONS = {
  ...DEFAULT_REWRITE_OPTIONS,
  warp: true,
  warpMinBlocks: 2,
  inlineTemps: true,
  inlineProcedures: true,
  unrollLoops: true,
  foldConstants: true,
  optimizeRecurrences: true,
  minify: true,
  minifyAggressive: false,
};

const DEFAULT_MINIFY_OPTIONS = {
  compress: true,
  level: 9,
  compactIds: true,
  dropUnusedAssets: true,
  dropOrphanBlocks: true,
  dropUnusedVariables: false,
  stripComments: false,
};

let nativeAddon = null;
let nativeChecked = false;
let wasmModule = null;
let wasmPromise = null;

const textDecoder = new TextDecoder();

function isNodeRuntime() {
  return typeof process !== 'undefined' && Boolean(process.versions?.node);
}

async function tryLoadNative() {
  if (nativeChecked) return nativeAddon;
  nativeChecked = true;
  if (!isNodeRuntime()) return null;
  if (process.env.XYO_OPTIMIZER_BACKEND === 'wasm') return null;

  const key = `${process.platform}-${process.arch}`;
  const spec = process.env.XYO_OPTIMIZER_NAPI_PATH || NAPI_TARGETS[key];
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
      const mod = await import('./wasm/xyo_optimizer_wasm.mjs');
      const factory = mod.default || mod.createXyoOptimizerWasm;
      wasmModule = await factory(wasmOptions);
      return wasmModule;
    })();
  }
  return wasmPromise;
}

function readWasmString(mod, ptr, len) {
  if (!len) return '';
  return textDecoder.decode(mod.HEAPU8.subarray(ptr, ptr + len));
}

function readWasmBytes(mod, ptr, len) {
  if (!len) return new Uint8Array(0);
  return mod.HEAPU8.slice(ptr, ptr + len);
}

function readWasmResult(mod) {
  const ok = mod._xyo_opt_result_ok() !== 0;
  const error = readWasmString(
    mod,
    mod._xyo_opt_result_error_ptr(),
    mod._xyo_opt_result_error_len()
  );
  const data = readWasmBytes(
    mod,
    mod._xyo_opt_result_data_ptr(),
    mod._xyo_opt_result_data_len()
  );
  const statsRaw = readWasmString(
    mod,
    mod._xyo_opt_result_stats_ptr(),
    mod._xyo_opt_result_stats_len()
  );
  return {
    ok,
    error,
    data,
    stats: statsRaw ? JSON.parse(statsRaw) : null,
  };
}

function runWasmRewrite(mod, data, baseOptions, options = {}) {
  const o = { ...baseOptions, ...options };
  mod._xyo_opt_set_rewrite_options(
    o.warp ? 1 : 0,
    o.warpMinBlocks,
    o.inlineTemps ? 1 : 0,
    o.inlineProcedures ? 1 : 0,
    o.unrollLoops ? 1 : 0,
    o.foldConstants ? 1 : 0,
    o.optimizeRecurrences ? 1 : 0,
    o.unrollLimit,
    o.unrollBodyLimit,
    o.unrollNonWarp ? 1 : 0,
    o.inlineLimitBlocks,
    o.maxBlocks,
    o.minify ? 1 : 0,
    o.minifyAggressive ? 1 : 0
  );

  const input = data instanceof Uint8Array ? data : new Uint8Array(data);
  const ptr = mod._xyo_opt_alloc(input.length);
  try {
    mod.HEAPU8.set(input, ptr);
    mod._xyo_opt_rewrite_sb3(ptr, input.length);
  } finally {
    mod._xyo_opt_free(ptr);
  }
  return readWasmResult(mod);
}

function runWasmMinify(mod, data, options = {}) {
  const o = { ...DEFAULT_MINIFY_OPTIONS, ...options };
  mod._xyo_opt_set_minify_options(
    o.compress ? 1 : 0,
    o.level,
    o.compactIds ? 1 : 0,
    o.dropUnusedAssets ? 1 : 0,
    o.dropOrphanBlocks ? 1 : 0,
    o.dropUnusedVariables ? 1 : 0,
    o.stripComments ? 1 : 0
  );

  const input = data instanceof Uint8Array ? data : new Uint8Array(data);
  const ptr = mod._xyo_opt_alloc(input.length);
  try {
    mod.HEAPU8.set(input, ptr);
    mod._xyo_opt_minify_sb3(ptr, input.length);
  } finally {
    mod._xyo_opt_free(ptr);
  }
  return readWasmResult(mod);
}

/**
 * Initialize the optimizer backend (prefers N-API in Node.js, falls back to WASM).
 */
export async function init(options = {}) {
  const prefer = options.backend || 'auto';
  if (prefer !== 'wasm') {
    const addon = await tryLoadNative();
    if (addon) return 'napi';
    if (prefer === 'napi') {
      throw new Error(
        'Native N-API addon for @spriteone-dev/xyo-optimizer is not available on this platform.'
      );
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

export async function rewriteSb3(data, options) {
  if (getBackend() === 'uninitialized') {
    await init();
  }
  if (nativeAddon) {
    return nativeAddon.rewriteSb3(data, options);
  }
  return runWasmRewrite(wasmModule, data, DEFAULT_REWRITE_OPTIONS, options);
}

export async function optimizeSb3(data, options) {
  if (getBackend() === 'uninitialized') {
    await init();
  }
  if (nativeAddon) {
    return nativeAddon.optimizeSb3(data, options);
  }
  return runWasmRewrite(wasmModule, data, DEFAULT_OPTIMIZE_OPTIONS, options);
}

export async function minifySb3(data, options) {
  if (getBackend() === 'uninitialized') {
    await init();
  }
  if (nativeAddon) {
    return nativeAddon.minifySb3(data, options);
  }
  return runWasmMinify(wasmModule, data, options);
}
