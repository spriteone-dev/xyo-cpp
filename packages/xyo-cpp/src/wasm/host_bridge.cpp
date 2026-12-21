// xyo-cpp: wasm JIT のホストブリッジ実装（EM_JS）。
//
// 生成モジュールは次の import を期待する:
//   env.memory : ランタイムの WebAssembly.Memory（-sIMPORTED_MEMORY で JS 提供）
//   env.h      : ヘルパディスパッチャ (i32 id, i32 a, i32 b) -> i32
//                 実体はランタイムの xyo_wasm_h（-sEXPORTED_FUNCTIONS で公開）
//
// これにより生成コードは「ランタイムのメモリを直接読み書き」し
// 「ランタイムのヘルパを呼び戻す」ことができる。yield しないスクリプト
// だけを対象にするため、中断・再開は不要（1 回の呼び出しで完走する）。
#include "host_bridge.hpp"
#include "module_cache.hpp"
#include "../ir/execution_abi.hpp"
#include <unordered_map>
#include <cstdlib>
#include <vector>

namespace xyo::wasm {
namespace {
bool capturingAot = false;
std::unordered_map<int, std::vector<uint8_t>> capturedAot;
}
void beginAotCapture() { capturedAot.clear(); capturingAot = true; }
void endAotCapture() { capturingAot = false; capturedAot.clear(); }
const std::vector<uint8_t>& aotCapturedBytes(int handle) {
    static const std::vector<uint8_t> empty;
    auto it = capturedAot.find(handle);
    return it == capturedAot.end() ? empty : it->second;
}
}

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>

EM_JS(int, xyo___has_host_optimizer, (), {
  return typeof Module['xyoOptimizeWasm'] === 'function' ? 1 : 0;
});

EM_JS(int, xyo___instantiate, (const void* ptr, int len, int optimize, int entryKind), {
  try {
    var mods = Module['xyoModules'] || (Module['xyoModules'] = []);
    var mem = Module['wasmMemory'] || (typeof wasmMemory !== 'undefined' ? wasmMemory : null);
    if (!mem) return -1;
    var bytes = new Uint8Array(mem.buffer).slice(ptr, ptr + len);
    if (optimize) {
      var optimizer = Module['xyoOptimizeWasm'];
      if (typeof optimizer !== 'function') return -1;
      var result = optimizer(bytes);
      if (result instanceof Uint8Array) bytes = result;
      else if (result instanceof ArrayBuffer) bytes = new Uint8Array(result);
      else if (ArrayBuffer.isView(result))
        bytes = new Uint8Array(result.buffer, result.byteOffset, result.byteLength);
      else throw new TypeError('xyoOptimizeWasm must return binary bytes');
    }
    if (typeof Module['xyoCaptureWasm'] === 'function')
      Module['xyoCaptureWasm'](bytes);
    var mod = new WebAssembly.Module(bytes);
    var inst = new WebAssembly.Instance(mod, {
      env: {
        memory: mem,
        h: Module['_xyo_wasm_h'],
        // Keep the hot timer import as a tiny JS builtin trampoline. Calling
        // the exported runtime function would re-enter the host WASM module
        // for every sensing/days2000 evaluation; Date.now() is exactly the
        // millisecond wall clock used by xyo::rt::daysSince2000().
        now: function() { return (Date.now() - 946684800000) / 86400000; },
        // xyo::rt::mod is exactly fmod followed by Scratch's sign correction.
        // Keep it in JS instead of re-entering the host WASM module.
        mod: function(lhs, rhs) {
          var r = lhs % rhs;
          if (r / rhs < 0) r += rhs;
          return r;
        },
        mathop: Module['_xyo_wasm_mathop'],
        // Scratch's reference implementation is JavaScript. V8's Math.sin,
        // Math.cos and Math.atan are bit-identical to the bundled fdlibm
        // kernels used by the interpreter, while avoiding a host-WASM
        // re-entry for every generated-code trig evaluation.
        jssin: Math.sin,
        jscos: Math.cos,
        jsatan: Math.atan,
        mathtable: Module['_xyo_wasm_math_table'],
        lettereq: Module['_xyo_wasm_letter_eq'],
        asciicache: Module['_xyo_wasm_ascii_cache'],
        g: Module['xyoFullHelper'] || Module['_xyo_full_aot_g'],
        gSlots: Module['xyoFullHelper'] || Module['_xyo_full_aot_g'],
      },
    });
    var free = Module['xyoFreeModules'];
    var handle;
    if (free && free.length) {
      handle = free.pop();
      mods[handle] = inst;
    } else {
      mods.push(inst);
      handle = mods.length - 1;
    }
    // Generated entries have a fixed ABI declared by the compiler call site.
    // Put them directly into the host instance's funcref table so repeated
    // script/checkpoint execution can remain wasm-to-wasm calls instead of
    // crossing back through this EM_JS bridge every time.
    var tableIndex = -1;
    if (inst.exports && typeof inst.exports.f === 'function' &&
        (entryKind === 1 || entryKind === 2) &&
        typeof wasmTable !== 'undefined' &&
        wasmTable && typeof wasmTable.grow === 'function') {
      var directEntry = entryKind === 2 ? inst.exports.fn : inst.exports.f;
      if (typeof directEntry === 'function') {
        var freeTable = Module['xyoFreeTableIndexes'] ||
          (Module['xyoFreeTableIndexes'] = []);
        if (freeTable.length) {
          tableIndex = freeTable.pop();
        } else {
          wasmTable.grow(1);
          tableIndex = wasmTable.length - 1;
        }
        wasmTable.set(tableIndex, directEntry);
        var tableIndexes = Module['xyoTableIndexes'] ||
          (Module['xyoTableIndexes'] = []);
        tableIndexes[handle] = tableIndex;
        var register = Module[entryKind === 2
          ? '_xyo_wasm_register_numeric_table'
          : '_xyo_wasm_register_hot_table'];
        if (typeof register === 'function') register(handle, tableIndex);
      }
    }
    return handle;
  } catch (e) {
    if (Module['printErr'])
      Module['printErr']('xyo: wasm instantiate failed: ' + e);
    else if (typeof console !== 'undefined' && console.error)
      console.error('xyo: wasm instantiate failed: ' + e);
    return -1;
  }
});

EM_JS(int, xyo___invoke, (int handle, int ctx), {
  try {
    var mods = Module['xyoModules'];
    var inst = mods && mods[handle];
    if (!inst) return -1;
    var fns = Module['xyoHotFns'] || (Module['xyoHotFns'] = []);
    var fn = fns[handle];
    if (!fn) {
      if (!inst.exports || typeof inst.exports.f !== 'function') return -1;
      fn = inst.exports.f;
      fns[handle] = fn;
    }
    return (fn(ctx) | 0);
  } catch (e) {
    if (Module['printErr'])
      Module['printErr']('xyo: wasm invocation failed: ' + e);
    return -1;
  }
});

EM_JS(int, xyo___invoke_numeric, (int handle, int slots, int frame), {
  try {
    var mods = Module['xyoModules'];
    var inst = mods && mods[handle];
    if (!inst) return -1;
    var fns = Module['xyoNumericFns'] || (Module['xyoNumericFns'] = []);
    var fn = fns[handle];
    if (!fn) {
      if (!inst.exports || typeof inst.exports.f !== 'function') return -1;
      fn = inst.exports.f;
      fns[handle] = fn;
    }
    // Numeric CFG modules export an i32 status wrapper precisely so this
    // boundary stays a plain JS number rather than a BigInt allocation.
    return fn(slots, frame);
  } catch (e) {
    if (Module['printErr'])
      Module['printErr']('xyo: numeric CFG invocation failed: ' + e);
    return -1;
  }
});

EM_JS(void, xyo___release, (int handle), {
  var mods = Module['xyoModules'];
  if (mods && handle >= 0 && handle < mods.length) {
    mods[handle] = null;
    var tableIndexes = Module['xyoTableIndexes'];
    var tableIndex = tableIndexes && tableIndexes[handle];
    if (typeof tableIndex === 'number' && tableIndex >= 0) {
      if (typeof wasmTable !== 'undefined' && wasmTable)
        wasmTable.set(tableIndex, null);
      var freeTable = Module['xyoFreeTableIndexes'] ||
        (Module['xyoFreeTableIndexes'] = []);
      freeTable.push(tableIndex);
      tableIndexes[handle] = -1;
      var registerNumeric = Module['_xyo_wasm_register_numeric_table'];
      if (typeof registerNumeric === 'function') registerNumeric(handle, -1);
      var registerHot = Module['_xyo_wasm_register_hot_table'];
      if (typeof registerHot === 'function') registerHot(handle, -1);
    }
    var fns = Module['xyoNumericFns'];
    if (fns) fns[handle] = null;
    var hotFns = Module['xyoHotFns'];
    if (hotFns) hotFns[handle] = null;
    var free = Module['xyoFreeModules'] || (Module['xyoFreeModules'] = []);
    free.push(handle);
  }
});

namespace xyo::wasm {
namespace {
std::vector<int> numericTableIndexes;
std::vector<int> hotTableIndexes;

void registerTableIndex(std::vector<int>& indexes, int handle, int tableIndex) {
    if (handle < 0) return;
    if (size_t(handle) >= indexes.size())
        indexes.resize(size_t(handle) + 1, -1);
    indexes[size_t(handle)] = tableIndex;
}
}

int numericTableIndex(int handle) {
    if (handle < 0 || size_t(handle) >= numericTableIndexes.size()) return -1;
    return numericTableIndexes[size_t(handle)];
}

extern "C" void xyo_wasm_register_numeric_table(int handle, int tableIndex) {
    registerTableIndex(numericTableIndexes, handle, tableIndex);
}

extern "C" void xyo_wasm_register_hot_table(int handle, int tableIndex) {
    registerTableIndex(hotTableIndexes, handle, tableIndex);
}

bool hasHostOptimizer() { return xyo___has_host_optimizer() != 0; }

int instantiate(const void* bytes, int len, bool optimizeWithHost,
                InstantiateEntryKind entryKind) {
    // インクリメンタルキャッシュのフックは初回に結ぶ。生ブリッジは
    // EM_JS エクスポートを直接呼ぶ。configureModuleCache は再設定
    // でも安全（同じ関数を指すだけ）。
    static const bool configured = [] {
        configureModuleCache(
            [](const void* p, int n, bool opt, int kind) {
                return xyo___instantiate(p, n, int(opt), kind);
            },
            [](int h) { xyo___release(h); });
        return true;
    }();
    (void)configured;
    const int handle = instantiateModuleCached(
        bytes, size_t(len), optimizeWithHost, int(entryKind));
    // Export uses the builtin emitter, not a host optimizer, so these are
    // exactly the bytes instantiated by the build-time runtime. キャッシュ
    // ヒットで instantiate がスキップされても、渡された bytes は同内容
    // （完全一致）なので capture も正確。
    if (capturingAot && handle >= 0 && !optimizeWithHost)
        capturedAot[handle] = std::vector<uint8_t>(
            static_cast<const uint8_t*>(bytes),
            static_cast<const uint8_t*>(bytes) + len);
    return handle;
}

int invoke(int handle, int ctxPtr) {
    static const bool directEnabled = [] {
        const char* env = std::getenv("XYO_WASM_HOT_DIRECT");
        return !(env && env[0] == '0' && env[1] == '\0');
    }();
    if (directEnabled && handle >= 0 &&
        size_t(handle) < hotTableIndexes.size()) {
        const int tableIndex = hotTableIndexes[size_t(handle)];
        if (tableIndex >= 0) {
            using HotExport = int (*)(int);
            const auto fn = reinterpret_cast<HotExport>(
                static_cast<uintptr_t>(tableIndex));
            return fn(ctxPtr);
        }
    }
    return xyo___invoke(handle, ctxPtr);
}

uint64_t invokeNumeric(int handle, int slotsPtr, int framePtr) {
    static const bool directEnabled = [] {
        const char* env = std::getenv("XYO_WASM_NUMERIC_DIRECT");
        return !(env && env[0] == '0' && env[1] == '\0');
    }();
    int status = -1;
    if (directEnabled && handle >= 0 &&
        size_t(handle) < numericTableIndexes.size()) {
        const int tableIndex = numericTableIndexes[size_t(handle)];
        if (tableIndex >= 0) {
            using NumericExport = uint64_t (*)(int, int);
            const auto fn = reinterpret_cast<NumericExport>(
                static_cast<uintptr_t>(tableIndex));
            return fn(slotsPtr, framePtr);
        }
    }
    status = xyo___invoke_numeric(handle, slotsPtr, framePtr);
    if (status == 0)
        return ir::NumericExecutionAbi::status(ir::NumericRunStatus::Completed);
    if (status == 1)
        return ir::NumericExecutionAbi::status(ir::NumericRunStatus::Yielded);
    // Traps, missing module handles, and invalid results all map to the
    // SAME portable rollback code that native LLVM emits for failed
    // resumable CFGs. Nothing has yet been published to Scratch variables.
    return ir::NumericExecutionAbi::status(ir::NumericRunStatus::Failed);
}

void release(int handle) {
    // キャッシュ管理のハンドルは参照カウントだけ減らし、実際の JS release
    // は参照が 0 になったときだけ行われる。管理外（-1 など）は生パスへ。
    if (releaseModuleCached(handle)) return;
    xyo___release(handle);
}

} // namespace xyo::wasm

#else  // !EMSCRIPTEN

namespace xyo::wasm {

bool hasHostOptimizer() { return false; }
int instantiate(const void*, int, bool, InstantiateEntryKind) { return -1; }
int invoke(int, int) { return -1; }
uint64_t invokeNumeric(int, int, int) { return UINT64_MAX; }
int numericTableIndex(int) { return -1; }

void release(int) {}

} // namespace xyo::wasm

#endif
