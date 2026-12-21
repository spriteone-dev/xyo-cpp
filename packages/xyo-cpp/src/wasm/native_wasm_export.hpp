// xyo-cpp: export a Scratch project as a static HTML application using the
// native backend's direct xyo-dialect -> WebAssembly lowering.
//
// Prefer direct WASM with relocatable string constants, then use resumable
// full AOT for scripts that cannot use the transactional ABI. The emitted
// directory contains index.html, player.js, browser.js, browser.wasm,
// project.sb3, aot.json, svg.json and build.json.
#pragma once

#include <string>

namespace xyo {

struct Runtime;

namespace wasm {

/// Compile scripts with native::lowerNativeWasm and serialize the result as a
/// `native-wasm` JSON bundle.  `compiled`, `total` and `fallbacks` are optional
/// diagnostics.  Returns false only on infrastructure errors (bad JSON,
/// file I/O); unsupported scripts are counted as fallbacks.
bool compileNativeWasmBundle(Runtime& runtime, std::string& json,
                             int* compiled = nullptr, int* total = nullptr,
                             int* fallbacks = nullptr, std::string* error = nullptr,
                             bool progress = false, int* resumable = nullptr);

/// Write a complete HTML export directory.  `runtimeDir` must contain
/// browser.js, browser.wasm, player.js and index.html (tools/native-html
/// prepare.py produces such a directory).  The output directory must not
/// already exist.  Returns a CLI process exit status.
int exportNativeHtml(const char* project, const char* outputDir,
                     const char* runtimeDir, bool progress = false,
                     bool singleFile = false);

} // namespace wasm
} // namespace xyo
