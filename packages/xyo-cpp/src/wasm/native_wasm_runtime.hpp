// xyo-cpp: browser runtime assets bundled into the native xyo CLI for
// `xyo html`.  The generated header comes from runtime/native-html/.
#pragma once

#include <string>
#include <vector>

namespace xyo::wasm {

struct EmbeddedNativeHtmlRuntime {
    bool available = false;
    std::vector<unsigned char> browserJs;
    std::vector<unsigned char> browserWasm;
    std::vector<unsigned char> playerJs;
    std::vector<unsigned char> indexHtml;
    std::string error;
};

/// Decompress and return the built-in runtime.  Returns available=false when
/// the build was configured without XYO_EMBED_NATIVE_HTML_RUNTIME.
EmbeddedNativeHtmlRuntime embeddedNativeHtmlRuntime();

} // namespace xyo::wasm
