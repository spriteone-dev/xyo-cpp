// Emscripten-compatible ES module loader for the pure-Zig `xyo_mir_wasm.wasm`.
// Matches the `createXyoMir` / `XyoMirWasmModule` contract expected by
// `packages/wasm/src/compiler/mir-lower.ts` (`HEAPU8`, `UTF8ToString`,
// `_malloc`, `_free`, `_xyo_mir_optimize_sb3_json`,
// `_xyo_mir_optimize_sb3_text`, `_xyo_mir_last_error`).

const textDecoder = new TextDecoder('utf-8');

async function loadWasmBytes(wasmUrl) {
  if (typeof process !== 'undefined' && process.versions?.node && wasmUrl.protocol === 'file:') {
    const { readFile } = await import('node:fs/promises');
    return await readFile(wasmUrl);
  }
  const resp = await fetch(wasmUrl);
  if (!resp.ok) {
    throw new Error(`xyo-mir: failed to fetch ${wasmUrl}: ${resp.status} ${resp.statusText}`);
  }
  return new Uint8Array(await resp.arrayBuffer());
}

export default async function createXyoMir(options = {}) {
  let bytes = options.wasmBinary;
  if (!bytes) {
    const wasmUrl = options.locateFile
      ? new URL(options.locateFile('xyo_mir_wasm.wasm', import.meta.url), import.meta.url)
      : new URL('./xyo_mir_wasm.wasm', import.meta.url);
    bytes = await loadWasmBytes(wasmUrl);
  }

  const { instance } = await WebAssembly.instantiate(bytes, {});
  const exports = instance.exports;
  const memory = exports.memory;

  const mod = {
    get HEAPU8() {
      return new Uint8Array(memory.buffer);
    },
    UTF8ToString(ptr) {
      if (!ptr) return '';
      const mem = new Uint8Array(memory.buffer);
      let end = ptr;
      while (end < mem.length && mem[end] !== 0) end++;
      return textDecoder.decode(mem.subarray(ptr, end));
    },
    _malloc(len) {
      return exports.xyo_mir_alloc(len);
    },
    _free(ptr) {
      exports.xyo_mir_free(ptr);
    },
    _xyo_mir_optimize_sb3_json(dataPtr, length) {
      return exports.xyo_mir_optimize_sb3_json(dataPtr, length);
    },
    _xyo_mir_optimize_sb3_text(dataPtr, length) {
      return exports.xyo_mir_optimize_sb3_text(dataPtr, length);
    },
    _xyo_mir_last_error() {
      return exports.xyo_mir_last_error();
    },
    exports,
  };

  return mod;
}
