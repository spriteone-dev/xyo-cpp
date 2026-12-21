// xyo-cpp: loader for native-wasm precompiled script modules on the
// Emscripten native backend.  The bundle is opt-in via XYO_NATIVE_WASM.
#pragma once

#include <memory>

namespace xyo {
class Thread;
struct Runtime;
struct Block;
namespace wasm {
struct HotCode;

/// True when a valid XYO_NATIVE_WASM bundle was found and parsed.
bool nativeWasmBundleActive();

/// Return the precompiled HotCode for `top`, or null when the bundle has no
/// entry for this script.  The returned module uses the normal transactional
/// slots ABI and is safe to run through executeHot().
std::shared_ptr<HotCode> loadNativeWasmBundleScript(Thread& thread,
                                                    Runtime& runtime,
                                                    const Block* top);

} // namespace wasm
} // namespace xyo
