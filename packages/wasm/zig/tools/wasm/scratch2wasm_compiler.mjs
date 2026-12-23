// Emscripten-compatible ES module loader for the pure-Zig
// `scratch2wasm_compiler.wasm` (built by `zig build wasm` in this package).
// Mirrors the `xyo_mir_wasm.mjs` loader contract (`HEAPU8`, `UTF8ToString`,
// `_malloc`, `_free`) and maps the underscore-prefixed Emscripten names to
// the bridge exports (`s2w_alloc`, `s2w_free`, `s2w_compile_sb3`,
// `s2w_result_wasm_ptr`, `s2w_result_wasm_len`, `s2w_result_meta_ptr`,
// `s2w_result_meta_len`, `s2w_last_error`).

const textDecoder = new TextDecoder('utf-8');

async function loadWasmBytes(wasmUrl) {
  if (typeof process !== 'undefined' && process.versions?.node && wasmUrl.protocol === 'file:') {
    const { readFile } = await import('node:fs/promises');
    return await readFile(wasmUrl);
  }
  const resp = await fetch(wasmUrl);
  if (!resp.ok) {
    throw new Error(`scratch2wasm: failed to fetch ${wasmUrl}: ${resp.status} ${resp.statusText}`);
  }
  return new Uint8Array(await resp.arrayBuffer());
}

export async function createScratch2WasmCompiler(options = {}) {
  let bytes = options.wasmBinary;
  if (!bytes) {
    const wasmUrl = options.locateFile
      ? new URL(options.locateFile('scratch2wasm_compiler.wasm', import.meta.url), import.meta.url)
      : new URL('./scratch2wasm_compiler.wasm', import.meta.url);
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
      return exports.s2w_alloc(len);
    },
    _free(ptr) {
      exports.s2w_free(ptr);
    },
    _s2w_compile_sb3(dataPtr, length) {
      return exports.s2w_compile_sb3(dataPtr, length);
    },
    _s2w_result_wasm_ptr() {
      return exports.s2w_result_wasm_ptr();
    },
    _s2w_result_wasm_len() {
      return exports.s2w_result_wasm_len();
    },
    _s2w_result_meta_ptr() {
      return exports.s2w_result_meta_ptr();
    },
    _s2w_result_meta_len() {
      return exports.s2w_result_meta_len();
    },
    _s2w_last_error() {
      return exports.s2w_last_error();
    },
    // Convenience wrapper: stage `.sb3` bytes, compile natively, copy the
    // outputs out. Throws with the bridge's `s2w_last_error` text on failure.
    compileSb3(input) {
      const data = input instanceof Uint8Array ? input : new Uint8Array(input);
      const ptr = exports.s2w_alloc(data.length);
      if (!ptr) {
        throw new Error(`scratch2wasm: ${this.UTF8ToString(exports.s2w_last_error()) || 'out of memory'}`);
      }
      try {
        new Uint8Array(memory.buffer).set(data, ptr);
        const status = exports.s2w_compile_sb3(ptr, data.length);
        if (status !== 0) {
          throw new Error(`scratch2wasm: ${this.UTF8ToString(exports.s2w_last_error()) || 'compile failed'}`);
        }
        const wasmPtr = exports.s2w_result_wasm_ptr();
        const wasmLen = exports.s2w_result_wasm_len();
        const metaPtr = exports.s2w_result_meta_ptr();
        const metaLen = exports.s2w_result_meta_len();
        const mem = new Uint8Array(memory.buffer);
        const wasm = wasmPtr ? mem.slice(wasmPtr, wasmPtr + wasmLen) : new Uint8Array(0);
        const metadataJson = metaPtr
          ? textDecoder.decode(mem.subarray(metaPtr, metaPtr + metaLen))
          : '';
        return { wasm, metadataJson };
      } finally {
        exports.s2w_free(ptr);
      }
    },
    exports,
  };

  return mod;
}

export default createScratch2WasmCompiler;
