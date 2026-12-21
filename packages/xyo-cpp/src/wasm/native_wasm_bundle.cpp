// xyo-cpp: load precompiled native-backend WASM modules in the Emscripten
// runtime.  The bundle only replaces profile-free compilation of the same
// script; missing entries in a valid bundle run in the interpreter.
#include "native_wasm_bundle.hpp"
#include "hot_jit.hpp"
#include "full_aot.hpp"
#include "host_bridge.hpp"
#include "../core/gc.hpp"
#include "../core/json.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"
#include "../engine/thread.hpp"
#include "../engine/runtime.hpp"
#include "../model/target.hpp"
#include "../model/blocks.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace xyo::wasm {
namespace {

struct Bundle {
    bool ok = false;
    std::string path;
    std::unordered_map<std::string, JsonValue> scripts;
};

std::string scriptKey(Thread& thread, Runtime& runtime, const Block* top) {
    for (size_t i = 0; i < runtime.targets.size(); ++i)
        if (runtime.targets[i] && thread.target &&
            runtime.targets[i]->sprite == thread.target->sprite)
            return std::to_string(i) + ":" + top->id;
    return {};
}

const Bundle& bundle() {
    static const Bundle value = [] {
        Bundle result;
        const char* path = std::getenv("XYO_NATIVE_WASM");
        if (!path || !*path) return result;
        result.path = path;
        std::ifstream input(path, std::ios::binary);
        if (!input) return result;
        std::string text((std::istreambuf_iterator<char>(input)), {});
        const JsonValue root = jsonParse(text);
        if (root.get("version").asNumber() != 1 ||
            root.get("mode").asString() != "native-wasm" ||
            !root.get("scripts").isObject())
            return result;
        for (const auto& entry : root.get("scripts").asObject())
            result.scripts.emplace(entry.first, entry.second);
        result.ok = true;
        return result;
    }();
    return value;
}

bool parseHex(const std::string& text, std::vector<uint8_t>& out) {
    if (text.empty() || (text.size() & 1) || text.size() / 2 > 64 * 1024 * 1024)
        return false;
    out.reserve(text.size() / 2);
    for (size_t i = 0; i < text.size(); i += 2) {
        uint8_t value = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = text[i + k];
            const int digit = c >= '0' && c <= '9' ? c - '0'
                            : c >= 'a' && c <= 'f' ? c - 'a' + 10
                            : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return false;
            value = uint8_t(value * 16 + digit);
        }
        out.push_back(value);
    }
    return true;
}

bool readStringArray(const JsonValue& value, std::vector<std::string>& out) {
    if (!value.isArray()) return false;
    for (const auto& item : value.asArray()) {
        if (!item.isString()) return false;
        out.push_back(item.asString());
    }
    return true;
}

// Strings referenced by precompiled module immediates must stay alive for
// the lifetime of the JIT engine (the modules are process-wide).
struct LiteralRoots {
    std::mutex mutex;
    std::vector<SStr*> strings;
    LiteralRoots() {
        Gc::get().addRootProvider(this, [this](Gc& gc) {
            std::lock_guard<std::mutex> lock(mutex);
            for (SStr* s : strings) gc.markPtr(s);
        });
    }
};

LiteralRoots& literalRoots() {
    static LiteralRoots roots;
    return roots;
}

bool decodePlaceholder(const uint8_t* p, uint32_t& index) {
    uint64_t value = 0;
    for (int i = 0; i < 9; ++i) {
        if (!(p[i] & 0x80)) return false;
        value |= uint64_t(p[i] & 0x7f) << (7 * i);
    }
    if (p[9] != 0) return false;  // non-negative literal index, zero padded
    if (value > UINT32_MAX) return false;
    index = static_cast<uint32_t>(value);
    return true;
}

void encodeTagged(uint8_t* p, uint64_t bits) {
    // Tagged strings live in the low 48 bits, so the value is positive.
    int64_t v = static_cast<int64_t>(bits);
    for (int i = 0; i < 9; ++i) {
        p[i] = uint8_t(v & 0x7f) | 0x80;
        v >>= 7;
    }
    p[9] = uint8_t(v & 0x7f);
}

std::shared_ptr<HotCode> restoreRecord(const JsonValue& record) {
    if (record.get("format").asString() == "full-aot-v1")
        return restoreFullAot(record);
    if (record.get("format").asString() != "native-wasm-v1") return {};
    std::vector<uint8_t> bytes;
    if (!parseHex(record.get("module").asString(), bytes)) return {};
    std::vector<std::string> slots, lists;
    if (!readStringArray(record.get("slots"), slots) ||
        !readStringArray(record.get("lists"), lists))
        return {};
    const JsonValue& writableJson = record.get("writable");
    if (!writableJson.isArray() || writableJson.size() != slots.size())
        return {};
    std::vector<uint8_t> writable;
    writable.reserve(slots.size());
    for (const auto& item : writableJson.asArray()) {
        if (!item.isNumber()) return {};
        const double value = item.asNumber();
        if (!(value >= 0 && value <= 2) || value != static_cast<int>(value))
            return {};
        writable.push_back(static_cast<uint8_t>(value));
    }
    if (!record.get("literals").isArray() || !record.get("relocs").isArray())
        return {};
    std::vector<SStr*> literals;
    for (const auto& literal : record.get("literals").asArray()) {
        if (!literal.isArray()) return {};
        std::u16string text;
        for (const auto& unit : literal.asArray()) {
            if (!unit.isNumber()) return {};
            const double value = unit.asNumber();
            if (!(value >= 0 && value <= 65535) ||
                value != static_cast<int>(value))
                return {};
            text.push_back(static_cast<char16_t>(value));
        }
        SStr* created = SStr::create(text);
        {
            // Root immediately: the next SStr allocation may trigger GC.
            LiteralRoots& roots = literalRoots();
            std::lock_guard<std::mutex> lock(roots.mutex);
            roots.strings.push_back(created);
        }
        literals.push_back(created);
    }
    for (const auto& reloc : record.get("relocs").asArray()) {
        if (!reloc.isNumber()) return {};
        const double offsetValue = reloc.asNumber();
        if (!(offsetValue >= 1) || offsetValue != static_cast<int>(offsetValue))
            return {};
        const size_t offset = static_cast<size_t>(offsetValue);
        if (offset + 10 > bytes.size() || bytes[offset - 1] != 0x42)
            return {};
        uint32_t index = 0;
        if (!decodePlaceholder(bytes.data() + offset, index) ||
            index >= literals.size())
            return {};
        const uint64_t bits = Value::string(literals[index]).bits;
        if (bits >> 63) return {};
        encodeTagged(bytes.data() + offset, bits);
    }
#if defined(__EMSCRIPTEN__) && defined(XYO_JIT)
    const int handle = instantiate(bytes.data(), static_cast<int>(bytes.size()),
                                   false, InstantiateEntryKind::Hot);
    if (handle < 0) return {};
    auto hot = std::make_shared<HotCode>(handle, std::move(slots));
    hot->writableSlots = std::move(writable);
    hot->listIds = std::move(lists);
    hot->usesStringHost = record.get("usesStringHost").asBool();
    hot->usesDirectListAccess = record.get("usesDirectListAccess").asBool();
    return hot;
#else
    (void)bytes;
    return {};
#endif
}

} // namespace

bool nativeWasmBundleActive() { return bundle().ok; }

std::shared_ptr<HotCode> loadNativeWasmBundleScript(Thread& thread,
                                                    Runtime& runtime,
                                                    const Block* top) {
    const Bundle& current = bundle();
    if (!current.ok || !top || !thread.target || thread.stackClick ||
        thread.updateMonitor)
        return {};
    const std::string key = scriptKey(thread, runtime, top);
    if (key.empty()) return {};
    auto it = current.scripts.find(key);
    if (it == current.scripts.end()) return {};
    auto hot = restoreRecord(it->second);
    if (hot && std::getenv("XYO_NATIVE_WASM_VERBOSE"))
        std::fprintf(stderr, "xyo-native-wasm: loaded %s\n", top->id.c_str());
    return hot;
}

} // namespace xyo::wasm
