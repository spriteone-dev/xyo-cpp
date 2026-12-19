// Emscripten / WASM C ABI binding for @spriteone-dev/xyo-optimizer.
#include "xyo_optimizer/sb3_minify.hpp"
#include "xyo_optimizer/sb3_rewrite.hpp"

#include <emscripten/emscripten.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

xyo::optimizer::Sb3RewriteOptions g_rewriteOpts;
xyo::optimizer::Sb3MinifyOptions g_minifyOpts;

bool g_ok = false;
std::string g_error;
std::vector<uint8_t> g_data;
std::string g_statsJson;

void appendJsonEscaped(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

std::string serializeRewriteStats(const xyo::optimizer::Sb3RewriteStats& s) {
    std::string out;
    out.reserve(256 + s.log.size() * 64);
    out += "{";
    out += "\"procsScanned\":" + std::to_string(s.procsScanned) + ",";
    out += "\"procsWarped\":" + std::to_string(s.procsWarped) + ",";
    out += "\"procsInlined\":" + std::to_string(s.procsInlined) + ",";
    out += "\"loopsUnrolled\":" + std::to_string(s.loopsUnrolled) + ",";
    out += "\"foldOps\":" + std::to_string(s.foldOps) + ",";
    out += "\"recurrencesOptimized\":" + std::to_string(s.recurrencesOptimized) + ",";
    out += "\"tempsInlined\":" + std::to_string(s.tempsInlined) + ",";
    out += "\"blocksBefore\":" + std::to_string(s.blocksBefore) + ",";
    out += "\"blocksAfter\":" + std::to_string(s.blocksAfter) + ",";
    out += "\"projectJsonIn\":" + std::to_string(s.projectJsonIn) + ",";
    out += "\"projectJsonOut\":" + std::to_string(s.projectJsonOut) + ",";
    out += "\"outputBytes\":" + std::to_string(s.outputBytes) + ",";
    out += "\"log\":[";
    for (size_t i = 0; i < s.log.size(); ++i) {
        if (i > 0) out.push_back(',');
        appendJsonEscaped(out, s.log[i]);
    }
    out += "]}";
    return out;
}

std::string serializeMinifyStats(const xyo::optimizer::Sb3MinifyStats& s) {
    std::string out;
    out.reserve(256);
    out += "{";
    out += "\"inputBytes\":" + std::to_string(s.inputBytes) + ",";
    out += "\"outputBytes\":" + std::to_string(s.outputBytes) + ",";
    out += "\"projectJsonIn\":" + std::to_string(s.projectJsonIn) + ",";
    out += "\"projectJsonOut\":" + std::to_string(s.projectJsonOut) + ",";
    out += "\"blocksBefore\":" + std::to_string(s.blocksBefore) + ",";
    out += "\"blocksAfter\":" + std::to_string(s.blocksAfter) + ",";
    out += "\"commentsBefore\":" + std::to_string(s.commentsBefore) + ",";
    out += "\"commentsAfter\":" + std::to_string(s.commentsAfter) + ",";
    out += "\"variablesBefore\":" + std::to_string(s.variablesBefore) + ",";
    out += "\"variablesAfter\":" + std::to_string(s.variablesAfter) + ",";
    out += "\"assetsBefore\":" + std::to_string(s.assetsBefore) + ",";
    out += "\"assetsAfter\":" + std::to_string(s.assetsAfter) + ",";
    out += "\"assetsDropped\":" + std::to_string(s.assetsDropped) + ",";
    out += "\"assetsDeduped\":" + std::to_string(s.assetsDeduped) + ",";
    out += "\"zipCompressed\":" + std::to_string(s.zipCompressed) + ",";
    out += "\"zipStored\":" + std::to_string(s.zipStored);
    out += "}";
    return out;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
void* xyo_opt_alloc(size_t size) {
    return std::malloc(size ? size : 1);
}

EMSCRIPTEN_KEEPALIVE
void xyo_opt_free(void* ptr) {
    std::free(ptr);
}

EMSCRIPTEN_KEEPALIVE
void xyo_opt_set_rewrite_options(
    int warp,
    int warpMinBlocks,
    int inlineTemps,
    int inlineProcedures,
    int unrollLoops,
    int foldConstants,
    int optimizeRecurrences,
    int unrollLimit,
    int unrollBodyLimit,
    int unrollNonWarp,
    int inlineLimitBlocks,
    int maxBlocks,
    int minify,
    int minifyAggressive) {
    g_rewriteOpts = xyo::optimizer::Sb3RewriteOptions{};
    g_rewriteOpts.warp = warp != 0;
    g_rewriteOpts.warpMinBlocks = static_cast<size_t>(warpMinBlocks > 0 ? warpMinBlocks : 0);
    g_rewriteOpts.inlineTemps = inlineTemps != 0;
    g_rewriteOpts.inlineProcedures = inlineProcedures != 0;
    g_rewriteOpts.unrollLoops = unrollLoops != 0;
    g_rewriteOpts.foldConstants = foldConstants != 0;
    g_rewriteOpts.optimizeRecurrences = optimizeRecurrences != 0;
    g_rewriteOpts.unrollLimit = static_cast<size_t>(unrollLimit > 0 ? unrollLimit : 0);
    g_rewriteOpts.unrollBodyLimit = static_cast<size_t>(unrollBodyLimit > 0 ? unrollBodyLimit : 0);
    g_rewriteOpts.unrollNonWarp = unrollNonWarp != 0;
    g_rewriteOpts.inlineLimitBlocks = static_cast<size_t>(inlineLimitBlocks > 0 ? inlineLimitBlocks : 0);
    g_rewriteOpts.maxBlocks = static_cast<size_t>(maxBlocks > 0 ? maxBlocks : 0);
    g_rewriteOpts.minify = minify != 0;
    g_rewriteOpts.minifyAggressive = minifyAggressive != 0;
}

EMSCRIPTEN_KEEPALIVE
void xyo_opt_set_minify_options(
    int compress,
    int level,
    int compactIds,
    int dropUnusedAssets,
    int dropOrphanBlocks,
    int dropUnusedVariables,
    int stripComments) {
    g_minifyOpts = xyo::optimizer::Sb3MinifyOptions{};
    g_minifyOpts.compress = compress != 0;
    g_minifyOpts.level = level;
    g_minifyOpts.compactIds = compactIds != 0;
    g_minifyOpts.dropUnusedAssets = dropUnusedAssets != 0;
    g_minifyOpts.dropOrphanBlocks = dropOrphanBlocks != 0;
    g_minifyOpts.dropUnusedVariables = dropUnusedVariables != 0;
    g_minifyOpts.stripComments = stripComments != 0;
}

EMSCRIPTEN_KEEPALIVE
int xyo_opt_rewrite_sb3(const uint8_t* ptr, size_t len) {
    auto res = xyo::optimizer::rewriteSb3(ptr, len, g_rewriteOpts);
    g_ok = res.ok;
    g_error = std::move(res.error);
    g_data = std::move(res.data);
    g_statsJson = serializeRewriteStats(res.stats);
    return g_ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int xyo_opt_minify_sb3(const uint8_t* ptr, size_t len) {
    auto res = xyo::optimizer::minifySb3(ptr, len, g_minifyOpts);
    g_ok = res.ok;
    g_error = std::move(res.error);
    g_data = std::move(res.data);
    g_statsJson = serializeMinifyStats(res.stats);
    return g_ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int xyo_opt_result_ok() { return g_ok ? 1 : 0; }

EMSCRIPTEN_KEEPALIVE
const uint8_t* xyo_opt_result_data_ptr() { return g_data.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_opt_result_data_len() { return g_data.size(); }

EMSCRIPTEN_KEEPALIVE
const char* xyo_opt_result_error_ptr() { return g_error.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_opt_result_error_len() { return g_error.size(); }

EMSCRIPTEN_KEEPALIVE
const char* xyo_opt_result_stats_ptr() { return g_statsJson.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_opt_result_stats_len() { return g_statsJson.size(); }

} // extern "C"
