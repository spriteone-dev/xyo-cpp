// xyo-cpp: bundled browser runtime for `xyo html`.
//
// The assets in runtime/native-html/ are produced by
// tools/native-html/prepare.py (browser.wasm is zlib-compressed to keep the
// CLI binary and generated header small).  CMake embeds them with
// cmake/embed_binary.cmake when XYO_EMBED_NATIVE_HTML_RUNTIME is ON.
#include "native_wasm_runtime.hpp"

#if defined(XYO_HAVE_EMBEDDED_NATIVE_HTML_RUNTIME)
#include "native_html_runtime.inc"
#include <zlib.h>
#include <cstddef>

namespace xyo::wasm {
namespace {
bool inflateZlib(const unsigned char* data, size_t size,
                 std::vector<unsigned char>& out, std::string* error) {
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) {
        if (error) *error = "zlib inflateInit failed";
        return false;
    }
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
    // The compressed asset is far below 4 GiB; split if a platform's uInt is
    // narrower in the future.
    size_t remaining = size;
    unsigned char chunk[65536];
    int rc = Z_OK;
    while (rc != Z_STREAM_END) {
        if (stream.avail_in == 0 && remaining) {
            const size_t take = remaining > 0x40000000u ? 0x40000000u : remaining;
            stream.avail_in = static_cast<uInt>(take);
            remaining -= take;
        }
        stream.next_out = chunk;
        stream.avail_out = sizeof(chunk);
        rc = inflate(&stream, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            inflateEnd(&stream);
            if (error) *error = "zlib inflate failed";
            return false;
        }
        const size_t produced = sizeof(chunk) - stream.avail_out;
        out.insert(out.end(), chunk, chunk + produced);
    }
    inflateEnd(&stream);
    return true;
}
} // namespace

EmbeddedNativeHtmlRuntime embeddedNativeHtmlRuntime() {
    EmbeddedNativeHtmlRuntime runtime;
    runtime.browserJs.assign(xyoNativeHtmlBrowserJs,
                             xyoNativeHtmlBrowserJs + xyoNativeHtmlBrowserJsSize);
    runtime.playerJs.assign(xyoNativeHtmlPlayerJs,
                            xyoNativeHtmlPlayerJs + xyoNativeHtmlPlayerJsSize);
    runtime.indexHtml.assign(xyoNativeHtmlIndexHtml,
                             xyoNativeHtmlIndexHtml + xyoNativeHtmlIndexHtmlSize);
    if (!inflateZlib(xyoNativeHtmlBrowserWasmZ, xyoNativeHtmlBrowserWasmZSize,
                     runtime.browserWasm, &runtime.error))
        return runtime;
    runtime.available = true;
    return runtime;
}

} // namespace xyo::wasm

#else

namespace xyo::wasm {

EmbeddedNativeHtmlRuntime embeddedNativeHtmlRuntime() {
    EmbeddedNativeHtmlRuntime runtime;
    runtime.error =
        "no built-in browser runtime (build with XYO_EMBED_NATIVE_HTML_RUNTIME=ON "
        "or pass --runtime / XYO_WEB_RUNTIME)";
    return runtime;
}

} // namespace xyo::wasm

#endif
