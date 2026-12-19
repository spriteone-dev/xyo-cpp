// Emscripten / WASM C ABI binding for @spriteone-dev/xyo-fmt.
#include "xyo_fmt/sb3_format.hpp"

#include <emscripten/emscripten.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

xyo::fmt::FormatOptions g_opts;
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

std::string serializeStats(const xyo::fmt::FormatStats& s) {
    std::string out;
    out.reserve(256 + s.targets.size() * 128);
    out += "{";
    out += "\"targetsProcessed\":" + std::to_string(s.targetsProcessed) + ",";
    out += "\"scriptsTotal\":" + std::to_string(s.scriptsTotal) + ",";
    out += "\"scriptsMoved\":" + std::to_string(s.scriptsMoved) + ",";
    out += "\"columnsTotal\":" + std::to_string(s.columnsTotal) + ",";
    out += "\"orphansFound\":" + std::to_string(s.orphansFound) + ",";
    out += "\"orphansDeleted\":" + std::to_string(s.orphansDeleted) + ",";
    out += "\"unusedProcsFound\":" + std::to_string(s.unusedProcsFound) + ",";
    out += "\"unusedProcsDeleted\":" + std::to_string(s.unusedProcsDeleted) + ",";
    out += "\"commentsShifted\":" + std::to_string(s.commentsShifted) + ",";
    out += "\"changed\":";
    out += (s.changed ? "true" : "false");
    out += ",\"targets\":[";
    for (size_t i = 0; i < s.targets.size(); ++i) {
        if (i > 0) out.push_back(',');
        const auto& t = s.targets[i];
        out += "{\"targetName\":";
        appendJsonEscaped(out, t.targetName);
        out += ",\"scriptsTotal\":" + std::to_string(t.scriptsTotal);
        out += ",\"scriptsMoved\":" + std::to_string(t.scriptsMoved);
        out += ",\"columnsCreated\":" + std::to_string(t.columnsCreated);
        out += ",\"orphansFound\":" + std::to_string(t.orphansFound);
        out += ",\"orphansDeleted\":" + std::to_string(t.orphansDeleted);
        out += ",\"unusedProcsFound\":" + std::to_string(t.unusedProcsFound);
        out += ",\"unusedProcsDeleted\":" + std::to_string(t.unusedProcsDeleted);
        out += ",\"commentsShifted\":" + std::to_string(t.commentsShifted);
        out += "}";
    }
    out += "]}";
    return out;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
void* xyo_fmt_alloc(size_t size) {
    return std::malloc(size ? size : 1);
}

EMSCRIPTEN_KEEPALIVE
void xyo_fmt_free(void* ptr) {
    std::free(ptr);
}

EMSCRIPTEN_KEEPALIVE
void xyo_fmt_set_options(
    int mode,
    double gridSize,
    double columnGap,
    double rowGap,
    double startX,
    double startY,
    double columnOverlapTolerance,
    int deleteOrphans,
    int deleteUnusedProcedures,
    int shiftAttachedComments,
    int alignFloatingComments,
    int compress,
    int compressLevel) {
    g_opts = xyo::fmt::FormatOptions{};
    if (mode == 1) {
        g_opts.mode = xyo::fmt::LayoutMode::SingleColumn;
    } else if (mode == 2) {
        g_opts.mode = xyo::fmt::LayoutMode::ByCategory;
    } else {
        g_opts.mode = xyo::fmt::LayoutMode::Columns;
    }
    g_opts.gridSize = gridSize;
    g_opts.columnGap = columnGap;
    g_opts.rowGap = rowGap;
    g_opts.startX = startX;
    g_opts.startY = startY;
    g_opts.columnOverlapTolerance = columnOverlapTolerance;
    g_opts.deleteOrphans = deleteOrphans != 0;
    g_opts.deleteUnusedProcedures = deleteUnusedProcedures != 0;
    g_opts.shiftAttachedComments = shiftAttachedComments != 0;
    g_opts.alignFloatingComments = alignFloatingComments != 0;
    g_opts.compress = compress != 0;
    g_opts.compressLevel = compressLevel;
}

EMSCRIPTEN_KEEPALIVE
int xyo_fmt_format_json(const char* ptr, size_t len) {
    auto res = xyo::fmt::formatProjectJson(std::string_view(ptr, len), g_opts);
    g_ok = res.ok;
    g_error = std::move(res.error);
    g_data.assign(res.json.begin(), res.json.end());
    g_statsJson = serializeStats(res.stats);
    return g_ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int xyo_fmt_format_sb3(const uint8_t* ptr, size_t len) {
    auto res = xyo::fmt::formatSb3(ptr, len, g_opts);
    g_ok = res.ok;
    g_error = std::move(res.error);
    g_data = std::move(res.data);
    g_statsJson = serializeStats(res.stats);
    return g_ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int xyo_fmt_result_ok() { return g_ok ? 1 : 0; }

EMSCRIPTEN_KEEPALIVE
const uint8_t* xyo_fmt_result_data_ptr() { return g_data.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_fmt_result_data_len() { return g_data.size(); }

EMSCRIPTEN_KEEPALIVE
const char* xyo_fmt_result_error_ptr() { return g_error.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_fmt_result_error_len() { return g_error.size(); }

EMSCRIPTEN_KEEPALIVE
const char* xyo_fmt_result_stats_ptr() { return g_statsJson.data(); }

EMSCRIPTEN_KEEPALIVE
size_t xyo_fmt_result_stats_len() { return g_statsJson.size(); }

} // extern "C"
