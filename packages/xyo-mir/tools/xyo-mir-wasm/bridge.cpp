// Emscripten C ABI bridge exposing xyo-mir's SB3 -> optimized MIR JSON pipeline
// for browser / JS consumers such as packages/wasm (scratch2wasm).
#include <cstddef>
#include <cstdint>
#include <string>

#include "xyo_mir/json.hpp"
#include "xyo_mir/lower_sb3.hpp"
#include "xyo_mir/mir.hpp"
#include "xyo_mir/opt.hpp"
#include "xyo_mir/printer.hpp"
#include "xyo_mir/sb3_parser.hpp"
#include "xyo_mir/verifier.hpp"

namespace {
std::string g_output;
std::string g_error;
} // namespace

extern "C" {

const char* xyo_mir_optimize_sb3_json(const uint8_t* data, size_t len) {
    g_output.clear();
    g_error.clear();
    if (!data || len == 0) {
        g_error = "empty input";
        return nullptr;
    }
    std::string perr;
    auto project = xyo::mir::parseSb3Bytes(data, len, "project", nullptr, &perr);
    if (!project.has_value()) {
        g_error = perr.empty() ? "failed to parse sb3" : perr;
        return nullptr;
    }
    std::string lerr;
    auto module = xyo::mir::lowerProject(*project, &lerr);
    if (!module.has_value()) {
        g_error = lerr.empty() ? "failed to lower sb3" : lerr;
        return nullptr;
    }
    xyo::mir::opt::optimizeModule(*module);
    const auto verify = xyo::mir::verifyModule(*module);
    if (!verify.ok()) {
        g_error = verify.errors.empty() ? "verification failed" : verify.errors.front().message;
        return nullptr;
    }
    g_output = xyo::mir::jsonStringify(xyo::mir::moduleToJson(*module));
    return g_output.c_str();
}

const char* xyo_mir_optimize_sb3_text(const uint8_t* data, size_t len) {
    g_output.clear();
    g_error.clear();
    if (!data || len == 0) {
        g_error = "empty input";
        return nullptr;
    }
    std::string perr;
    auto project = xyo::mir::parseSb3Bytes(data, len, "project", nullptr, &perr);
    if (!project.has_value()) {
        g_error = perr.empty() ? "failed to parse sb3" : perr;
        return nullptr;
    }
    std::string lerr;
    auto module = xyo::mir::lowerProject(*project, &lerr);
    if (!module.has_value()) {
        g_error = lerr.empty() ? "failed to lower sb3" : lerr;
        return nullptr;
    }
    xyo::mir::opt::optimizeModule(*module);
    g_output = xyo::mir::printModule(*module);
    return g_output.c_str();
}

const char* xyo_mir_last_error() {
    return g_error.c_str();
}

} // extern "C"
