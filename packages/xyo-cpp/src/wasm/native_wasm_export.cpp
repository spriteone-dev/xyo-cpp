// xyo-cpp: static HTML export using the native backend's direct
// xyo-dialect -> WebAssembly lowering.
//
// The exporter runs in the native xyo CLI.  It mirrors the native backend's
// compile() pipeline for every event script and serializes modules that use
// the transactional slots ABI.  String constants are emitted as fixed-width
// placeholders plus literals/relocs metadata, so the browser loader can
// allocate its own SStr objects and patch the immediates.  Scripts that the
// lowering cannot express run in the browser interpreter without retrying
// the same compiler on the main thread.
#include "native_wasm_export.hpp"
#if defined(XYO_JIT)
#include "native_wasm_bundle.hpp"
#include "full_aot.hpp"
#include "native_wasm_runtime.hpp"

#include "../core/fileio.hpp"
#include "../core/gc.hpp"
#include "../core/json.hpp"
#include "../core/value.hpp"
#include "../engine/runtime.hpp"
#include "../jit/native/lower_native_wasm.hpp"
#include "../load/sb3.hpp"
#include "../mlir/frontend_batch.hpp"
#include "../mlir/ir.hpp"
#include "../mlir/scratch_build.hpp"
#include "../model/blocks.hpp"
#include "../model/target.hpp"

#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace xyo::wasm {
namespace {

// ---------------------------------------------------------------- SHA-256 ---
// Build metadata binds the player, project, bundle and SVG manifest.  The
// player verifies it with the shipped pure-JS implementation on plain HTTP as
// well as https (where Web Crypto is available).
struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint8_t buffer[64]{};
    size_t bufferLen = 0;
    uint64_t total = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
                   (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const void* data, size_t size) {
        const auto* p = static_cast<const uint8_t*>(data);
        total += size;
        while (size) {
            const size_t take = std::min(size, size_t(64) - bufferLen);
            std::memcpy(buffer + bufferLen, p, take);
            bufferLen += take;
            p += take;
            size -= take;
            if (bufferLen == 64) {
                block(buffer);
                bufferLen = 0;
            }
        }
    }

    std::string finishHex() {
        const uint64_t bits = total * 8;
        update("\x80", 1);
        uint8_t zero = 0;
        while (bufferLen != 56) update(&zero, 1);
        uint8_t length[8];
        for (int i = 0; i < 8; ++i)
            length[i] = uint8_t(bits >> (56 - i * 8));
        update(length, 8);
        static const char* hex = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i)
            for (int shift = 28; shift >= 0; shift -= 4)
                out.push_back(hex[(h[i] >> shift) & 15]);
        return out;
    }
};

std::string sha256Hex(const void* data, size_t size) {
    Sha256 sha;
    sha.update(data, size);
    return sha.finishHex();
}

std::string sha256Hex(const std::string& text) {
    return sha256Hex(text.data(), text.size());
}

// ------------------------------------------------- single-file HTML export ---
// `xyo html --single` embeds every asset in one HTML file so it can be opened
// directly in a browser without a server.  Binary payloads are gzip-deflated
// (zlib windowBits 31) and base64-encoded; the player inflates them with the
// platform DecompressionStream API.
bool gzipDeflate(const void* data, size_t size, std::vector<uint8_t>& out) {
    z_stream stream{};
    // windowBits 31 = 15 + 16 → gzip container (what DecompressionStream wants).
    if (deflateInit2(&stream, 9, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return false;
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
    stream.avail_in = static_cast<uInt>(size);
    out.resize(deflateBound(&stream, static_cast<uLong>(size)));
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&stream, Z_FINISH);
    const bool ok = rc == Z_STREAM_END;
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return ok;
}

std::string base64Encode(const void* data, size_t size) {
    static const char* table =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* p = static_cast<const uint8_t*>(data);
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t a = p[i];
        const uint32_t b = i + 1 < size ? p[i + 1] : 0;
        const uint32_t c = i + 2 < size ? p[i + 2] : 0;
        const uint32_t triple = (a << 16) | (b << 8) | c;
        out.push_back(table[(triple >> 18) & 63]);
        out.push_back(table[(triple >> 12) & 63]);
        out.push_back(i + 1 < size ? table[(triple >> 6) & 63] : '=');
        out.push_back(i + 2 < size ? table[triple & 63] : '=');
    }
    return out;
}

// Serialize one asset as a JSON entry: {"gz":true,"data":"<base64>"}.
bool appendEmbeddedEntry(std::string& json, const char* name,
                         const void* data, size_t size, bool& first) {
    std::vector<uint8_t> packed;
    if (!gzipDeflate(data, size, packed)) return false;
    if (!first) json.push_back(',');
    first = false;
    json += "\n  \"";
    json += name;
    json += "\":{\"gz\":true,\"data\":\"";
    json += base64Encode(packed.data(), packed.size());
    json += "\"}";
    return true;
}

// --------------------------------------------------------------- file I/O ---
bool readBytes(const std::string& path, std::vector<uint8_t>& out) {
    std::FILE* file = fopenUtf8(path.c_str(), "rb");
    if (!file) return false;
    out.clear();
    uint8_t chunk[16384];
    size_t n;
    while ((n = std::fread(chunk, 1, sizeof(chunk), file)) > 0)
        out.insert(out.end(), chunk, chunk + n);
    const bool ok = !std::ferror(file);
    std::fclose(file);
    return ok;
}

bool readText(const std::string& path, std::string& out) {
    std::vector<uint8_t> bytes;
    if (!readBytes(path, bytes)) return false;
    out.assign(bytes.begin(), bytes.end());
    return true;
}

bool writeBytes(const std::string& path, const void* data, size_t size) {
    std::FILE* file = fopenUtf8(path.c_str(), "wb");
    if (!file) return false;
    const bool ok = size == 0 || std::fwrite(data, 1, size, file) == size;
    return std::fclose(file) == 0 && ok;
}

bool writeText(const std::string& path, const std::string& text) {
    return writeBytes(path, text.data(), text.size());
}

bool isRegularFile(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

std::string hexOf(const std::vector<uint8_t>& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 15]);
    }
    return out;
}

struct ScriptResult {
    bool compiled = false;
    std::string reason;
    native::NativeWasmLowered lowered;
};

// The same lowering pipeline as NativeBackend::compile under Emscripten,
// including the unoptimized retry fallback.
ScriptResult compileScript(Target* target,
                           Blocks& blocks, const Block* top,
                           const std::string& entryName,
                           std::vector<SStr*>& keepAlive,
                           mlir::TargetAnalysis& analysis) {
    ScriptResult result;
    mlir::Module module;
    module.singleSpawn = top->opcode == "event_whenflagclicked";
    module.scriptRootId = top->id;
    analysis.seedIntegers(module);
    mlir::BuildOptions options;
    options.coroMode = true;
    options.target = target;
    const mlir::StringPinner pin = [&keepAlive](const xyo::Value& value) -> uint64_t {
        if (value.isString()) {
            if (SStr* s = value.asStrPtr()) keepAlive.push_back(s);
        }
        return value.bits;
    };
    std::map<std::string, std::string> procNames;
    const mlir::BuildOutcome built = mlir::buildScriptFromBlocks(
        module, blocks, top->id, entryName, pin, &procNames, &options);
    if (!built.ok) {
        result.reason = "frontend: " + built.reason;
        return result;
    }
    analysis.annotateNumbers(module);
    std::vector<mlir::Diagnostic> errors;
    if (!mlir::verify(module, &errors)) {
        result.reason = "verify: " + (errors.empty() ? std::string("?") : errors.front().message);
        return result;
    }
    native::NativeWasmLowered unoptimized = native::lowerNativeWasm(module, entryName, true);
    mlir::PassStats stats;
    mlir::runStandardPipeline(module, &stats);
    if (!mlir::verify(module, &errors)) {
        result.reason = "verify after pipeline: " +
                        (errors.empty() ? std::string("?") : errors.front().message);
        return result;
    }
    for (void* s : module.pinnedStrings)
        keepAlive.push_back(static_cast<SStr*>(s));
    native::NativeWasmLowered optimized = native::lowerNativeWasm(module, entryName, true);
    native::NativeWasmLowered lowered =
        optimized.ok ? std::move(optimized) : std::move(unoptimized);
    if (!lowered.ok || lowered.bytes.empty()) {
        result.reason = "lowering: " + lowered.error;
        return result;
    }
    if (lowered.procedureArgCount != 0) {
        result.reason = "procedure entry ABI is not a script entry";
        return result;
    }
    result.compiled = true;
    result.lowered = std::move(lowered);
    return result;
}

std::string scriptKey(size_t targetIndex, const std::string& id) {
    return std::to_string(targetIndex) + ":" + id;
}

JsonValue svgManifest(const Runtime& runtime) {
    struct Asset {
        double scale = 1.0;
        std::vector<uint8_t> source;
    };
    std::map<std::string, Asset> assets;
    for (Target* target : runtime.targets) {
        if (!target || !target->sprite) continue;
        for (const Costume& costume : target->sprite->costumes) {
            if (costume.dataFormat != "svg" || costume.data.empty()) continue;
            std::string name = costume.md5;
            if (name.empty()) name = costume.assetId + ".svg";
            if (name.empty()) continue;
            double resolution = costume.bitmapResolution;
            if (!std::isfinite(resolution)) resolution = 1.0;
            resolution = std::max(1.0, resolution);
            const double scale = resolution <= std::numeric_limits<double>::max() / 2.0
                                     ? 2.0 * resolution
                                     : std::numeric_limits<double>::max();
            auto& asset = assets[name];
            if (scale > asset.scale || asset.source.empty()) {
                asset.scale = std::max(asset.scale, scale);
                asset.source = costume.data;
            }
        }
    }
    JsonArray array;
    for (const auto& [name, asset] : assets) {
        if (asset.source.empty()) continue;
        std::string source(asset.source.begin(), asset.source.end());
        if (source.empty()) continue;
        array.emplace_back(JsonObject{{"name", name},
                                      {"source", std::move(source)},
                                      {"scale", asset.scale}});
    }
    return JsonObject{{"version", 1}, {"assets", std::move(array)}};
}

} // namespace

bool compileNativeWasmBundle(Runtime& runtime, std::string& json,
                             int* compiledOut, int* totalOut,
                             int* fallbackOut, std::string* error, bool progress, int* resumableOut) {
    if (compiledOut) *compiledOut = 0;
    if (totalOut) *totalOut = 0;
    if (fallbackOut) *fallbackOut = 0;
    if (error) error->clear();

    mlir::ensureRuntimeEvalHooks();
    std::vector<SStr*> keepAlive;
    void* rootKey = &keepAlive;
    Gc::get().addRootProvider(rootKey, [&keepAlive](Gc& gc) {
        for (SStr* s : keepAlive) gc.markPtr(s);
    });

    JsonObject scripts;
    JsonArray failures;
    int total = 0, compiled = 0, resumable = 0;
    int expected = 0;
    if (progress) {
        for (Target* target : runtime.targets) {
            if (!target || !target->blocks || !target->isOriginal) continue;
            for (const auto& id : target->blocks->getScripts()) {
                const Block* top = target->blocks->getBlock(id);
                if (top && runtime.getIsHat(top->opcode)) ++expected;
            }
        }
    }
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastUpdate{};
    int lastPercent = -5;
    auto report = [&] {
        if (!progress) return;
        const int percent = expected ? int(100LL * total / expected) : 100;
        const auto now = Clock::now();
        if (total < expected && percent < lastPercent + 5 &&
            now - lastUpdate < std::chrono::seconds(1)) return;
        std::fprintf(stderr, "[html 3/5] WASM 変換 %3d%%  %d/%d  (direct: %d, resumable: %d, fallback: %d)\n",
                     percent, total, expected, compiled - resumable, resumable, total - compiled);
        std::fflush(stderr);
        lastUpdate = now;
        lastPercent = percent;
    };
    mlir::ReachableRoots reach;
    int targetIndex = -1;
    for (Target* target : runtime.targets) {
        ++targetIndex;
        if (!target || !target->blocks || !target->isOriginal) continue;
        mlir::TargetAnalysis analysis(runtime, target, target->blocks, reach);
        for (const std::string& scriptId : target->blocks->getScripts()) {
            const Block* top = target->blocks->getBlock(scriptId);
            // Only event entry scripts are compiled by the backend at spawn.
            // Procedure definitions are reachable through their callers and
            // are emitted inside the caller's module.
            if (!top || !runtime.getIsHat(top->opcode)) continue;
            report();
            ++total;
            const std::string entryName = "xyo_html_" + std::to_string(total);
            ScriptResult result = compileScript(target, *target->blocks,
                                                top, entryName, keepAlive, analysis);
            if (!result.compiled) {
                // The transactional slots ABI cannot suspend or replay side
                // effects. Compile those scripts with explicit continuation PCs.
                std::string why;
                if (!runtime.getIsEdgeActivatedHat(top->opcode)) {
                    auto record = compileFullAot(*target->blocks, top, why, true);
                    if (why.empty() && record.isObject()) {
                        scripts[scriptKey(targetIndex, scriptId)] = std::move(record);
                        ++compiled;
                        ++resumable;
                        continue;
                    }
                } else {
                    why = "edge predicate requires interpreter dispatch";
                }
                failures.emplace_back(JsonObject{{"script", scriptKey(targetIndex, scriptId)},
                                                 {"error", result.reason}, {"resumableError", why}});
                continue;
            }
            JsonArray slots, lists, writable, literals, relocs;
            for (const std::string& id : result.lowered.slotIds)
                slots.emplace_back(id);
            for (const std::string& id : result.lowered.listIds)
                lists.emplace_back(id);
            for (uint8_t value : result.lowered.writableSlots)
                writable.emplace_back(static_cast<int>(value));
            for (const std::u16string& text : result.lowered.stringLiterals) {
                JsonArray units;
                units.reserve(text.size());
                for (char16_t unit : text)
                    units.emplace_back(static_cast<int>(unit));
                literals.emplace_back(std::move(units));
            }
            for (uint32_t offset : result.lowered.stringRelocs)
                relocs.emplace_back(static_cast<double>(offset));
            if (writable.size() != slots.size()) {
                failures.emplace_back(JsonObject{{"script", scriptKey(targetIndex, scriptId)},
                                                 {"error", "slot metadata mismatch"}});
                continue;
            }
            JsonObject record{
                {"format", std::string("native-wasm-v1")},
                {"module", hexOf(result.lowered.bytes)},
                {"slots", std::move(slots)},
                {"lists", std::move(lists)},
                {"writable", std::move(writable)},
                {"usesStringHost", result.lowered.usesStringHost},
                {"usesDirectListAccess", result.lowered.usesDirectListAccess},
                {"literals", std::move(literals)},
                {"relocs", std::move(relocs)},
            };
            scripts[scriptKey(targetIndex, scriptId)] = std::move(record);
            ++compiled;
        }
    }
    report();
    Gc::get().removeRootProvider(rootKey);

    JsonObject bundle{
        {"version", 1},
        {"mode", std::string("native-wasm")},
        {"scripts", std::move(scripts)},
        {"failures", std::move(failures)},
        {"totalScripts", total},
        {"compiledScripts", compiled},
        {"directScripts", compiled - resumable},
        {"resumableScripts", resumable},
        {"fallbackScripts", total - compiled},
    };
    json = jsonStringify(bundle);
    if (resumableOut) *resumableOut = resumable;
    if (compiledOut) *compiledOut = compiled;
    if (totalOut) *totalOut = total;
    if (fallbackOut) *fallbackOut = total - compiled;
    return true;
}

int exportNativeHtml(const char* project, const char* outputDir,
                     const char* runtimeDir, bool progress, bool singleFile) {
    if (!project || !*project || !outputDir || !*outputDir) {
        std::fprintf(stderr, "html: project and output directory are required\n");
        return 2;
    }
    if (!runtimeDir || !*runtimeDir)
        runtimeDir = std::getenv("XYO_WEB_RUNTIME");

    auto stage = [progress](int step, const char* message) {
        if (!progress) return;
        std::fprintf(stderr, "[html %d/5] %s\n", step, message);
        std::fflush(stderr);
    };
    stage(1, "ブラウザランタイムを準備中");
    EmbeddedNativeHtmlRuntime runtimeFiles;
    if (runtimeDir && *runtimeDir) {
        const std::filesystem::path runtimePath = pathFromUtf8(runtimeDir);
        for (const char* name : {"browser.js", "browser.wasm", "player.js", "index.html"}) {
            if (!isRegularFile(runtimePath / name)) {
                std::fprintf(stderr, "html: runtime is missing %s\n", name);
                return 2;
            }
        }
        std::vector<uint8_t> bytes;
        auto readInto = [&](const char* name, std::vector<unsigned char>& out) {
            if (!readBytes((runtimePath / name).string(), bytes)) return false;
            out.assign(bytes.begin(), bytes.end());
            return true;
        };
        if (!readInto("browser.js", runtimeFiles.browserJs) ||
            !readInto("browser.wasm", runtimeFiles.browserWasm) ||
            !readInto("player.js", runtimeFiles.playerJs) ||
            !readInto("index.html", runtimeFiles.indexHtml)) {
            std::fprintf(stderr, "html: cannot read runtime files from %s\n", runtimeDir);
            return 2;
        }
        runtimeFiles.available = true;
    } else {
        runtimeFiles = embeddedNativeHtmlRuntime();
        if (!runtimeFiles.available) {
            std::fprintf(stderr, "html: %s\n", runtimeFiles.error.c_str());
            return 2;
        }
    }

    const std::filesystem::path outputPath = pathFromUtf8(outputDir);
    std::error_code ec;
    if (std::filesystem::exists(outputPath, ec)) {
        std::fprintf(stderr, "html: output directory already exists: %s\n", outputDir);
        return 2;
    }

    stage(2, "プロジェクトを読み込み中");
    std::vector<uint8_t> projectBytes;
    if (!readBytes(project, projectBytes) || projectBytes.empty()) {
        std::fprintf(stderr, "html: cannot read %s\n", project);
        return 1;
    }

    Runtime runtime;
    const Sb3LoadResult loaded =
        loadSb3File(runtime, projectBytes.data(), projectBytes.size());
    if (!loaded.ok) {
        std::fprintf(stderr, "html: %s\n", loaded.error.c_str());
        return 1;
    }
    std::string bundleText;
    int compiled = 0, total = 0, fallback = 0, resumable = 0;
    std::string compileError;
    if (!compileNativeWasmBundle(runtime, bundleText, &compiled, &total,
                                 &fallback, &compileError, progress, &resumable)) {
        std::fprintf(stderr, "html: %s\n", compileError.c_str());
        return 1;
    }
    stage(4, "HTML と関連ファイルを書き出し中");
    const std::string svg = jsonStringify(svgManifest(runtime));

    if (!outputPath.parent_path().empty())
        std::filesystem::create_directories(outputPath.parent_path(), ec);
    if (!std::filesystem::create_directory(outputPath, ec) || ec) {
        std::fprintf(stderr, "html: cannot create output directory %s\n", outputDir);
        return 1;
    }
    bool ok = true;
    auto writeAsset = [&](const char* name, const std::vector<unsigned char>& bytes) {
        if (!writeBytes((outputPath / name).string(), bytes.data(), bytes.size()))
            ok = false;
    };
    writeAsset("browser.js", runtimeFiles.browserJs);
    writeAsset("browser.wasm", runtimeFiles.browserWasm);
    writeAsset("player.js", runtimeFiles.playerJs);
    writeAsset("index.html", runtimeFiles.indexHtml);
    if (!ok) {
        std::fprintf(stderr, "html: failed to write runtime files\n");
        std::filesystem::remove_all(outputPath, ec);
        return 1;
    }
    if (!writeBytes((outputPath / "project.sb3").string(), projectBytes.data(), projectBytes.size()))
        ok = false;
    if (!writeText((outputPath / "aot.json").string(), bundleText)) ok = false;
    if (!writeText((outputPath / "svg.json").string(), svg)) ok = false;
    if (!ok) {
        std::fprintf(stderr, "html: failed to write output files\n");
        std::filesystem::remove_all(outputPath, ec);
        return 1;
    }

    stage(5, "SHA-256 を計算して build.json を作成中");
    JsonObject files;
    // Hash the exact buffers just written, without reopening the output files.
    files["browser.js"] = sha256Hex(runtimeFiles.browserJs.data(), runtimeFiles.browserJs.size());
    files["browser.wasm"] = sha256Hex(runtimeFiles.browserWasm.data(), runtimeFiles.browserWasm.size());
    files["project.sb3"] = sha256Hex(projectBytes.data(), projectBytes.size());
    files["aot.json"] = sha256Hex(bundleText);
    files["svg.json"] = sha256Hex(svg);
    JsonObject report{
        {"version", 1},
        {"mode", std::string("native-wasm")},
        {"compiledScripts", compiled},
        {"directScripts", compiled - resumable},
        {"resumableScripts", resumable},
        {"totalScripts", total},
        {"fallbackScripts", fallback},
        {"files", std::move(files)},
    };
    const std::string buildJson = jsonStringify(report) + "\n";
    if (!writeText((outputPath / "build.json").string(), buildJson)) {
        std::fprintf(stderr, "html: failed to write build.json\n");
        std::filesystem::remove_all(outputPath, ec);
        return 1;
    }

    // Single-file export: inline browser.js + the player script into
    // index.html, and embed every binary asset (plus build.json) as
    // gzip+base64 in a global XYO_EMBEDDED payload.  The resulting index.html
    // runs standalone — no server, no sibling files, no fetch/CORS concerns.
    if (singleFile) {
        std::string html(runtimeFiles.indexHtml.begin(), runtimeFiles.indexHtml.end());
        const std::string player(runtimeFiles.playerJs.begin(), runtimeFiles.playerJs.end());
        const std::string browser(runtimeFiles.browserJs.begin(), runtimeFiles.browserJs.end());
        std::string payload = "{\"version\":1,\"files\":{";
        bool first = true;
        bool okEmbed = true;
        okEmbed &= appendEmbeddedEntry(payload, "browser.wasm",
                                       runtimeFiles.browserWasm.data(),
                                       runtimeFiles.browserWasm.size(), first);
        okEmbed &= appendEmbeddedEntry(payload, "project.sb3", projectBytes.data(),
                                       projectBytes.size(), first);
        okEmbed &= appendEmbeddedEntry(payload, "aot.json", bundleText.data(),
                                       bundleText.size(), first);
        okEmbed &= appendEmbeddedEntry(payload, "svg.json", svg.data(), svg.size(), first);
        okEmbed &= appendEmbeddedEntry(payload, "build.json", buildJson.data(),
                                       buildJson.size(), first);
        payload += "\n}}";
        if (!okEmbed) {
            std::fprintf(stderr, "html: gzip compression failed\n");
            std::filesystem::remove_all(outputPath, ec);
            return 1;
        }
        std::string injection;
        injection.reserve(browser.size() + player.size() + payload.size() + 128);
        injection += "<script>\n";
        injection += browser;
        injection += "\n</script>\n<script>globalThis.XYO_EMBEDDED = ";
        injection += payload;
        injection += "\n</script>\n<script>\n";
        injection += player;
        injection += "\n</script>\n";
        const std::string marker = "<script src=\"player.js\"";
        const size_t pos = html.find(marker);
        if (pos == std::string::npos) {
            std::fprintf(stderr, "html: index.html is missing the player.js script tag\n");
            std::filesystem::remove_all(outputPath, ec);
            return 1;
        }
        // Replace the external script tag entirely with the inlined scripts:
        // a single-file export must not reference player.js at all.
        const size_t tagEnd = html.find('>', pos);
        if (tagEnd == std::string::npos) {
            std::fprintf(stderr, "html: malformed player.js script tag in index.html\n");
            std::filesystem::remove_all(outputPath, ec);
            return 1;
        }
        html.replace(pos, tagEnd - pos + 1, injection);
        if (!writeText((outputPath / "index.html").string(), html)) {
            std::fprintf(stderr, "html: failed to write single-file index.html\n");
            std::filesystem::remove_all(outputPath, ec);
            return 1;
        }
    }

    std::printf("html: %s scripts=%d precompiled=%d direct=%d resumable=%d fallback=%d%s\n",
                outputDir, total, compiled, compiled - resumable, resumable, fallback,
                singleFile ? " (single-file index.html — ブラウザで直接開けます)" : "");
    return 0;
}

#if defined(__EMSCRIPTEN__)
// Browser in-page export: the playground shell (web/shell.html) drops a
// project into MEMFS and calls this entrypoint to run the same compile
// pipeline as `xyo html` inside the browser.  Inputs/outputs are MEMFS
// files so the JS side can assemble and download the standalone HTML.
//
//   xyo_compile_html() -> 0 on success
//
// Paths are fixed because Emscripten-exported functions receive raw
// pointers, not JS strings: the shell writes the project to
// /export-in.sb3 and reads /export-aot.json + /export-svg.json.
// Returns non-zero and writes a UTF-8 message to /export-error.txt on
// failure.  The compile is synchronous and can take seconds for large
// projects; the shell runs it with a busy status and relies on Asyncify
// being unnecessary here (no sleeps occur in the pipeline).
extern "C" int xyo_compile_html() {
    auto fail = [](const std::string& message) {
        writeText("/export-error.txt", message);
        return 1;
    };
    constexpr const char* projectPath = "/export-in.sb3";
    std::vector<uint8_t> projectBytes;
    if (!readBytes(projectPath, projectBytes) || projectBytes.empty())
        return fail(std::string("cannot read ") + projectPath);
    Runtime runtime;
    const Sb3LoadResult loaded =
        loadSb3File(runtime, projectBytes.data(), projectBytes.size());
    if (!loaded.ok) return fail(loaded.error);
    std::string bundleText;
    int compiled = 0, total = 0, fallback = 0, resumable = 0;
    std::string compileError;
    if (!compileNativeWasmBundle(runtime, bundleText, &compiled, &total,
                                 &fallback, &compileError, false, &resumable))
        return fail(compileError);
    if (!writeText("/export-aot.json", bundleText))
        return fail("cannot write aot.json");
    const std::string svg = jsonStringify(svgManifest(runtime));
    if (!writeText("/export-svg.json", svg)) return fail("cannot write svg.json");
    return 0;
}
#endif
} // namespace xyo::wasm

#else  // !XYO_JIT

#include <cstdio>

namespace xyo::wasm {

bool compileNativeWasmBundle(Runtime&, std::string&, int* compiled, int* total,
                             int* fallback, std::string* error, bool, int* resumable) {
    if (resumable) *resumable = 0;
    if (compiled) *compiled = 0;
    if (total) *total = 0;
    if (fallback) *fallback = 0;
    if (error) *error = "xyo html requires a JIT build";
    return false;
}

int exportNativeHtml(const char*, const char*, const char*, bool, bool) {
    std::fprintf(stderr, "html: requires a build with XYO_JIT enabled\n");
    return 2;
}

} // namespace xyo::wasm

#endif  // XYO_JIT
