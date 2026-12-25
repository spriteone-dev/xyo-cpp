// xyo-cpp: util/cast.js の移植。
#include "cast.hpp"
#include "../ir/value_abi.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <array>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include "rng.hpp"
#include "slist.hpp"

namespace xyo::cast {

static bool strIsNotActuallyZero(const SStr* s) {
    if (!s) return true;                    // 空文字列
    const char16_t* data = s->data();
    for (uint32_t i = 0; i < s->len; ++i) {
        char16_t c = data[i];
        if ((c >= u'0' && c <= u'9') || c == 9) return false;
    }
    return true;
}

/// jsnum::toNumber の Infinity リテラル受理条件と同型
/// （trim + 符号除去 + "Infinity" 一致）。
static bool isInfinityLiteral(std::u16string_view sv) {
    size_t lo = 0, hi = sv.size();
    while (lo < hi && jsnum::isStrWhiteSpace(sv[lo])) ++lo;
    while (hi > lo && jsnum::isStrWhiteSpace(sv[hi - 1])) --hi;
    sv = sv.substr(lo, hi - lo);
    if (!sv.empty() && (sv[0] == u'+' || sv[0] == u'-'))
        sv.remove_prefix(1);
    return sv == u"Infinity";
}

bool isNotActuallyZero(Value v) {
    if (!v.isString()) return false;
    return strIsNotActuallyZero(v.asStrPtr());
}

// The state-dependent part of String -> Number is kept in one place for
// interpreter and JIT. Called only when the caller saw numState == 0.
// Concurrent publishers are safe because immutable SStr contents produce
// identical values; publishNumCache performs release/acquire synchronization.
static double parseNumberStringUncachedRaw(SStr* s) {
    if (s->isComposite() && s->numPrefixDefinitelyDead()) {
        const double invalid = std::numeric_limits<double>::quiet_NaN();
        s->publishNumCache(invalid, 2);
        return invalid;
    }
    // Numeric strings consisting of one ASCII digit need neither UTF-16
    // flattening nor the general ECMAScript parser. Publish the same state
    // (1 = genuinely numeric, including "0") as the generic path.
    if (s->len == 1 || s->len == 2) {
        // Flat strings store UTF-16 directly after the SStr header. Avoid
        // a non-inlined unitAt() call in the overwhelmingly common case;
        // composite strings still use unitAt() to avoid materialization.
        const bool flat = !s->isComposite() && !s->isLatin1();
        const char16_t* body = flat ? s->inlineBody() : nullptr;
        const char16_t first = flat ? body[0] : s->unitAt(0);
        if (s->len == 1) {
            if (first >= u'0' && first <= u'9') {
                const double d = static_cast<double>(first - u'0');
                s->publishNumCache(d, 1);
                return d;
            }
            // All other one-unit strings are either ECMAScript whitespace
            // (numeric zero) or invalid numeric literals. Keep Scratch's
            // historical numState distinction: TAB has numeric state 1,
            // other whitespace state 3, and invalid strings state 2.
            if (jsnum::isStrWhiteSpace(first)) {
                s->publishNumCache(0.0, first == u'\t' ? 1u : 3u);
                return 0.0;
            }
            const double invalid = std::numeric_limits<double>::quiet_NaN();
            s->publishNumCache(invalid, 2);
            return invalid;
        }
        if (s->len == 2 && (first == u'+' || first == u'-')) {
            const char16_t second = flat ? body[1] : s->unitAt(1);
            if (second >= u'0' && second <= u'9') {
                const double magnitude = static_cast<double>(second - u'0');
                const double result = first == u'-' ? -magnitude : magnitude;
                s->publishNumCache(result, 1);
                return result;
            }
        }
    }
    double d = jsnum::toNumber(s->view());
    uint32_t state;
    if (std::isnan(d)) state = 2;
    else if (d == 0 && strIsNotActuallyZero(s)) state = 3;
    else if (std::isinf(d) && isInfinityLiteral(s->view()))
        state = 4;
    else state = 1;
    s->publishNumCache(d, state);
    return state == 2 ? std::numeric_limits<double>::quiet_NaN() : d;
}

double parseNumberStringUncached(SStr* s) {
    double d = parseNumberStringUncachedRaw(s);
    return std::isnan(d) ? 0.0 : d;
}

/// Number(v) 相当（NaN を潰さない内部版）
static double numberOrNaNImpl(Value v) {
    if (v.isNumber()) return v.asNumberUnchecked();
    if (v.isBool()) return v.asBool() ? 1.0 : 0.0;
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        if (!s) return 0.0;                 // "" → +0
        // 文字列は不変 — パース結果を SStr 内にメモして再パースを防ぐ。
        // numState: 1=数値（compare でも数値）, 2=NaN,
        // 3=toNumber→0 だが isNotActuallyZero により compare では NaN,
        // 4=Infinity リテラル（"infinity" のような case 違いは
        //   state2 になるが文字列比較では等しい — state ショートカット
        //   で誤って非等値にしないため別 state にする）
        uint32_t state = s->loadNumState();
        if (state == 0) return parseNumberStringUncachedRaw(s);
        return state == 2
                   ? std::numeric_limits<double>::quiet_NaN()
                   : s->loadNumCache();
    }
    if (v.isColor()) {
        // JS では [r,g,b] 配列 → "r,g,b" → Number → NaN
        return std::numeric_limits<double>::quiet_NaN();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

double toNumberOrNaN(Value v) { return numberOrNaNImpl(v); }

double toNumber(Value v) {
    // Fast immediate tags are shared with LLVM/WASM's scratch-value ABI.
    // Heap strings retain the existing UTF-16 numeric cache/parser.
    const auto immediate = ir::toNumberImmediate(v.bits);
    if (!immediate.needsStringParse) return immediate.value;
    double n = numberOrNaNImpl(v);
    return std::isnan(n) ? 0.0 : n;
}

bool toBoolean(Value v) {
    if (v.isBool()) return v.asBool();
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        if (!s || s->len == 0) return false;          // ''
        if (s->len == 1 && s->data()[0] == u'0') return false; // '0'
        // 'false'（大文字小文字無視）
        if (s->len == 5) {
            static const char16_t kFalse[] = u"false";
            const char16_t* data = s->data();
            for (int i = 0; i < 5; ++i) {
                char16_t c = data[i];
                if (c >= u'A' && c <= u'Z') c += 32;
                if (c != kFalse[i]) return true;
            }
            return false;
        }
        return true;
    }
    if (v.isNumber()) {
        double d = v.asNumberUnchecked();
        return d != 0 && !std::isnan(d);    // 0/-0/NaN → false
    }
    if (v.isColor()) return true;           // JS: オブジェクトは truthy
    return false;
}

// Immutable SStr values commonly produced by string conversion. Return a
// rooted singleton instead of allocating on each interpreter/JIT call.
// The root provider is installed before any of these objects are allocated.
namespace {
enum class CommonString : uint8_t { Empty, True, False, Undefined };
SStr* g_commonStrings[4] = {};

SStr* commonString(CommonString value) {
    static const bool initialized = [] {
        Gc::get().addRootProvider(g_commonStrings, [](Gc& gc) {
            for (SStr* str : g_commonStrings) gc.markPtr(str);
        });
        g_commonStrings[0] = sstrFromAscii("");
        g_commonStrings[1] = sstrFromAscii("true");
        g_commonStrings[2] = sstrFromAscii("false");
        g_commonStrings[3] = sstrFromAscii("undefined");
        return true;
    }();
    (void)initialized;
    return g_commonStrings[static_cast<unsigned>(value)];
}
} // namespace

// Small integers repeat constantly in Scratch (`i ++ ""`, `join(i, ...)`).
// V8 keeps a number-string cache; return the same immutable SStr instead of
// formatting and allocating one per conversion. The entries are GC roots.
namespace {
constexpr int kSmallIntMin = -128;
constexpr int kSmallIntMax = 1023;
SStr* g_smallInts[kSmallIntMax - kSmallIntMin + 1] = {};

// Number-to-string conversion is deterministic and strings are immutable.
// Beyond the always-interned small integers, keep a bounded cache so hot
// conversion loops do not format and allocate the same values on every
// iteration. Each shard is a small open-addressed table with round-robin
// replacement once full. A replaced string can still be referenced through
// normal Scratch roots, while the cache itself remains bounded.
constexpr size_t kNumberStringCacheShards = 32;
constexpr size_t kNumberStringCacheSlots = 256;
struct NumberStringCacheShard {
    std::mutex mutex;
    std::array<std::atomic<uint64_t>, kNumberStringCacheSlots> bits{};
    std::array<std::atomic<SStr*>, kNumberStringCacheSlots> strings{};
    std::array<std::atomic<uint8_t>, kNumberStringCacheSlots> occupied{};
    // seqlock: authors write arrays under mutex between odd/even versions.
    // Readers can probe without taking the mutex unless a store raced.
    std::atomic<uint64_t> version{0};
    size_t nextReplacement = 0;
};
NumberStringCacheShard g_numberStringCache[kNumberStringCacheShards];

uint64_t numberKey(double d) {
    uint64_t key = 0;
    std::memcpy(&key, &d, sizeof(key));
    return key;
}

size_t numberStringCacheIndex(uint64_t key) {
    // splitmix64 finalizer: quarter/integer doubles share long runs of low
    // exponent bits, so hashing the raw bits directly clusters badly.
    key += 0x9E3779B97F4A7C15ull;
    key = (key ^ (key >> 30)) * 0xBF58476D1CE4E5B9ull;
    key = (key ^ (key >> 27)) * 0x94D049BB133111EBull;
    return static_cast<size_t>(key ^ (key >> 31));
}

bool numberStringCacheRoots() {
    static const bool registered = [] {
        Gc::get().addRootProvider(g_numberStringCache, [](Gc& g) {
            for (auto& shard : g_numberStringCache) {
                std::lock_guard<std::mutex> lk(shard.mutex);
                for (size_t i = 0; i < kNumberStringCacheSlots; ++i)
                    if (shard.occupied[i].load(std::memory_order_relaxed))
                        g.markPtr(shard.strings[i].load(std::memory_order_relaxed));
            }
        });
        return true;
    }();
    return registered;
}

std::pair<NumberStringCacheShard*, size_t> numberStringCacheLocation(
    uint64_t key) {
    const size_t h = numberStringCacheIndex(key);
    const size_t shardIndex = h & (kNumberStringCacheShards - 1);
    const size_t slot = (h / kNumberStringCacheShards) &
                        (kNumberStringCacheSlots - 1);
    return {&g_numberStringCache[shardIndex], slot};
}

SStr* lookupNumberStringCache(uint64_t key) {
    if (!numberStringCacheRoots()) return nullptr;
    const auto [shard, home] = numberStringCacheLocation(key);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint64_t v1 = shard->version.load(std::memory_order_acquire);
        if (v1 & 1) continue;
        size_t slot = home;
        SStr* found = nullptr;
        bool hit = false;
        for (size_t probe = 0; probe < kNumberStringCacheSlots; ++probe) {
            if (!shard->occupied[slot].load(std::memory_order_relaxed))
                break;
            if (shard->bits[slot].load(std::memory_order_relaxed) == key) {
                found = shard->strings[slot].load(std::memory_order_relaxed);
                hit = true;
                break;
            }
            slot = (slot + 1) & (kNumberStringCacheSlots - 1);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (shard->version.load(std::memory_order_relaxed) == v1)
            return hit ? found : nullptr;
    }
    // A concurrent store kept changing the shard; fall back to the lock.
    std::lock_guard<std::mutex> lk(shard->mutex);
    size_t slot = home;
    for (size_t probe = 0; probe < kNumberStringCacheSlots; ++probe) {
        if (!shard->occupied[slot].load(std::memory_order_relaxed))
            return nullptr;
        if (shard->bits[slot].load(std::memory_order_relaxed) == key)
            return shard->strings[slot].load(std::memory_order_relaxed);
        slot = (slot + 1) & (kNumberStringCacheSlots - 1);
    }
    return nullptr;
}

void storeNumberStringCache(uint64_t key, SStr* s) {
    if (!s) return;
    const auto [shard, home] = numberStringCacheLocation(key);
    std::lock_guard<std::mutex> lk(shard->mutex);
    const uint64_t v = shard->version.load(std::memory_order_relaxed);
    shard->version.store(v + 1, std::memory_order_release);
    size_t slot = home;
    size_t empty = kNumberStringCacheSlots;
    for (size_t probe = 0; probe < kNumberStringCacheSlots; ++probe) {
        if (!shard->occupied[slot].load(std::memory_order_relaxed)) {
            empty = slot;
            break;
        }
        if (shard->bits[slot].load(std::memory_order_relaxed) == key) {
            shard->strings[slot].store(s, std::memory_order_relaxed);
            shard->version.store(v + 2, std::memory_order_release);
            return;
        }
        slot = (slot + 1) & (kNumberStringCacheSlots - 1);
    }
    // Prefer insertion into an empty probe slot. Once a shard is full,
    // round-robin replacement keeps the bounded cache adaptive instead of
    // freezing whichever keys happened to arrive first.
    const size_t target = empty < kNumberStringCacheSlots
        ? empty
        : shard->nextReplacement++ & (kNumberStringCacheSlots - 1);
    shard->strings[target].store(s, std::memory_order_relaxed);
    shard->bits[target].store(key, std::memory_order_relaxed);
    shard->occupied[target].store(1, std::memory_order_relaxed);
    shard->version.store(v + 2, std::memory_order_release);
}

SStr* const* smallIntTable() {
    static SStr* const* table = [] {
        Gc::get().addRootProvider(g_smallInts, [](Gc& g) {
            for (SStr* s : g_smallInts) g.markPtr(s);
        });
        for (int i = kSmallIntMin; i <= kSmallIntMax; ++i) {
            SStr* str = sstrFromAscii(std::to_string(i));
            // A cached integer string has a known numeric meaning; avoid
            // running the cold parser the first time Scratch reads it back.
            str->publishNumCache(static_cast<double>(i), 1);
            g_smallInts[i - kSmallIntMin] = str;
        }
        return g_smallInts;
    }();
    return table;
}
} // namespace

SStr* smallIntString(double d) {
    // Check the range before conversion so NaN and huge values never reach an
    // out-of-range floating-to-integer conversion.
    if (!(d >= double(kSmallIntMin) && d <= double(kSmallIntMax))) return nullptr;
    const int i = static_cast<int>(d);
    if (double(i) != d) return nullptr;
    return smallIntTable()[i - kSmallIntMin];
}

// Canonical String(number) is ASCII and round-trips to the original number,
// except that String(-0) is "0" and reparses as positive zero. Seed the same
// cache states as numberOrNaNImpl without parsing the freshly formatted text.
// Exact fast path for short plain decimals (up to six fractional digits).
// The formatted decimal is only used when rounding back to double via an
// integer division reproduces the input exactly; the grid spacing is far
// above one ulp in this range, so no shorter decimal can round to the same
// value. Trailing zeros are stripped.
namespace {
constexpr std::array<char, 4000> makeTripleTable() {
    std::array<char, 4000> a{};
    for (int i = 0; i < 1000; ++i) {
        a[4 * i + 0] = char('0' + i / 100);
        a[4 * i + 1] = char('0' + (i / 10) % 10);
        a[4 * i + 2] = char('0' + i % 10);
    }
    return a;
}
inline constexpr auto kTriples = makeTripleTable();
}  // namespace

static SStr* shortDecimalString(double d) {
    if (!(d > -1000000.0 && d < 1000000.0)) return nullptr;
    const bool neg = d < 0.0;
    const double a = neg ? -d : d;
    if (a == 0.0) return nullptr;
    constexpr double kScale = 1000000.0;
    const double scaled = a * kScale + 0.5;
    if (!(scaled >= 1.0) || scaled >= 9007199254740992.0) return nullptr;
    const uint64_t u = static_cast<uint64_t>(scaled);
    if (static_cast<double>(u) / kScale != a) return nullptr;
    uint64_t ip = u / 1000000ull;
    uint32_t fr = uint32_t(u % 1000000ull);
    if (ip >= 1000000ull) return nullptr;
    char buf[32];
    size_t pos = 0;
    auto put3 = [&](uint32_t v) {
        const char* t = &kTriples[4 * v];
        buf[pos++] = t[0];
        buf[pos++] = t[1];
        buf[pos++] = t[2];
    };
    if (neg) buf[pos++] = '-';
    if (ip == 0) {
        buf[pos++] = '0';
    } else if (ip >= 100000) {
        put3(uint32_t(ip / 1000));
        put3(uint32_t(ip % 1000));
    } else if (ip >= 10000) {
        const uint32_t hi = uint32_t(ip / 1000);
        buf[pos++] = char('0' + hi / 10);
        buf[pos++] = char('0' + hi % 10);
        put3(uint32_t(ip % 1000));
    } else if (ip >= 1000) {
        buf[pos++] = char('0' + uint32_t(ip / 1000));
        put3(uint32_t(ip % 1000));
    } else if (ip >= 100) {
        put3(uint32_t(ip));
    } else if (ip >= 10) {
        buf[pos++] = char('0' + uint32_t(ip / 10));
        buf[pos++] = char('0' + uint32_t(ip % 10));
    } else {
        buf[pos++] = char('0' + uint32_t(ip));
    }
    if (fr) {
        int flen = 6;
        uint32_t tf = fr;
        while (flen > 0 && tf % 10 == 0) {
            tf /= 10;
            --flen;
        }
        const char* hi = &kTriples[4 * (fr / 1000)];
        const char* lo = &kTriples[4 * (fr % 1000)];
        buf[pos++] = '.';
        if (flen <= 3) {
            for (int i = 0; i < flen; ++i) buf[pos++] = hi[i];
        } else {
            buf[pos++] = hi[0];
            buf[pos++] = hi[1];
            buf[pos++] = hi[2];
            for (int i = 0; i < flen - 3; ++i) buf[pos++] = lo[i];
        }
    }
    SStr* s = sstrFromAscii(std::string_view(buf, pos));
    s->publishNumCache(d, 1);
    return s;
}

static SStr* numberToString(double d) {
    if (SStr* cached = smallIntString(d)) return cached;
    const uint64_t key = numberKey(d);
    if (SStr* cached = lookupNumberStringCache(key)) return cached;
    if (SStr* fast = shortDecimalString(d)) {
        storeNumberStringCache(key, fast);
        return fast;
    }
#if defined(XYO_NUM_TO_STR_DIRECT_BUFFER)
    // The number is formatted once into an on-stack buffer and copied
    // directly into the GC-owned UTF-16 string. Avoid an intermediate
    // std::string allocation for 16+ byte decimal representations.
    char buffer[64];
    const size_t length = jsnum::toChars(d, buffer);
    SStr* s = sstrFromAscii(std::string_view(buffer, length));
#else
    SStr* s = sstrFromAscii(jsnum::toString(d));
#endif
    const uint32_t state = std::isnan(d) ? 2 : (std::isinf(d) ? 4 : 1);
    const double parsed = std::isnan(d)
        ? std::numeric_limits<double>::quiet_NaN()
        : (d == 0 ? 0.0 : d);
    s->publishNumCache(parsed, state);
    storeNumberStringCache(key, s);
    return s;
}

SStr* toString(Value v) {
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        if (s) return s;
        return commonString(CommonString::Empty);
    }
    if (v.isNumber()) return numberToString(v.asNumberUnchecked());
    if (v.isBool())
        return commonString(v.asBool() ? CommonString::True
                                      : CommonString::False);
    if (v.isColor()) {
        char buf[24];
        uint64_t b = v.bits & 0xFFFFFF;
        int len = std::snprintf(buf, sizeof(buf), "%d,%d,%d",
                                int((b >> 16) & 0xFF), int((b >> 8) & 0xFF), int(b & 0xFF));
        return sstrFromAscii({buf, static_cast<size_t>(len)});
    }
    if (v.isUndefined()) return commonString(CommonString::Undefined);
    return commonString(CommonString::Empty);
}

Value toStringValue(Value v) {
    if (v.isString()) return v;
    if (v.isNumber()) return Value::string(numberToString(v.asNumberUnchecked()));
    if (v.isBool())
        return Value::string(commonString(v.asBool() ? CommonString::True
                                                      : CommonString::False));
    if (v.isColor()) {
        char buf[24];
        uint64_t b = v.bits & 0xFFFFFF;
        int len = std::snprintf(buf, sizeof(buf), "%d,%d,%d",
                                int((b >> 16) & 0xFF), int((b >> 8) & 0xFF), int(b & 0xFF));
        return Value::string(sstrFromAscii({buf, static_cast<size_t>(len)}));
    }
    if (v.isUndefined())
        return Value::string(commonString(CommonString::Undefined));
    return Value::emptyStr();
}

// Scratch comparisons use numeric ordering only for valid numeric operands.
// numState already records whether a parsed string's zero is lexical
// (state 3), so checking it avoids an O(length) rescan on *every* compare.
// Keep this separate from toNumber: arithmetic deliberately treats states
// 2/3 as zero, whereas comparisons must fall back to case-folded text.
bool numericCompareOperand(Value v, double& n) {
    if (v.isNumber()) {
        n = v.asNumberUnchecked();
        return !std::isnan(n);
    }
    if (v.isBool()) {
        n = v.asBool() ? 1.0 : 0.0;
        return true;
    }
    if (!v.isString()) return false;
    SStr* s = v.asStrPtr();
    if (!s) return false; // The empty string is a lexical zero, not numeric.
    uint32_t state = s->loadNumState();
    if (state == 0) {
        // Preserve the single shared parser and release/acquire num-cache.
        (void)parseNumberStringUncachedRaw(s);
        state = s->loadNumState();
    }
    if (state != 1 && state != 4) return false;
    n = s->loadNumCache();
    return true;
}

double compare(Value v1, Value v2) {
    // Identical boxed values, even canonical NaN, compare equal in Scratch:
    // NaN falls back to comparing the same "NaN" text.
    if (v1.bits == v2.bits) return 0.0;

    double n1 = 0.0, n2 = 0.0;
    const bool numeric1 = numericCompareOperand(v1, n1);
    const bool numeric2 = numericCompareOperand(v2, n2);
    if (numeric1 && numeric2) {
        // Subtracting two equal infinities would produce NaN; Scratch's
        // original Cast.compare explicitly treats those pairs as equal.
        if (n1 == n2 && std::isinf(n1)) return 0.0;
        return n1 - n2;
    }
    return compareStringsCaseInsensitive(toString(v1), toString(v2));
}

bool isInt(Value v) {
    if (v.isNumber()) {
        double d = v.asNumberUnchecked();
        if (std::isnan(d)) return true;
        return d == std::floor(d);
    }
    if (v.isBool()) return true;
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        if (!s) return true;
        const char16_t* data = s->data();
        for (uint32_t i = 0; i < s->len; ++i)
            if (data[i] == u'.') return false;
        return true;
    }
    return false;
}

bool isWhiteSpace(Value v) {
    // JS: val === null || (typeof val === 'string' && val.trim().length === 0)
    // 非文字列・非 null は false
    if (!v.isString()) return false;
    SStr* s = v.asStrPtr();
    if (!s) return true;
    const char16_t* data = s->data();
    for (uint32_t i = 0; i < s->len; ++i)
        if (!jsnum::isStrWhiteSpace(data[i])) return false;
    return true;
}

double toListIndexD(Value index, double length, bool acceptAll) {
    // util/cast.js toListIndex: 非数値は Number() 変換→NaN がそのまま返る
    // 経路を保持する（'all' で acceptAll=false 等）。
    double d = index.asNumberUnchecked();
    if (!index.isNumber()) {
        if (index.isString()) {
            SStr* s = index.asStrPtr();
            if (s) {
                auto sv = s->view();
                if (sv == u"all")
                    return acceptAll ? LIST_ALL : double(LIST_INVALID);
                if (sv == u"last")
                    return length > 0 ? length : double(LIST_INVALID);
                if (sv == u"random" || sv == u"any") {
                    if (length > 0)
                        return 1 + std::floor(
                            Rng::global().nextDouble() * length);
                    return LIST_INVALID;
                }
            }
        }
        d = numberOrNaNImpl(index);
    }
    d = std::floor(d);
    // Cast.toNumber() は NaN を 0 に潰すので、scratch-vm の toListIndex は
    // NaN を返さない（非数値は LIST_INVALID）。NaN を保持したまま返すと
    // listDelete 側の NaN 特別扱いが壊れたインデックスを作る。
    if (std::isnan(d)) return LIST_INVALID;
    if (d < 1 || d > length) return LIST_INVALID;
    return d;
}

int32_t listIndex(Value index, uint32_t length) {
    if (!index.isNumber()) {
        if (index.isString()) {
            SStr* s = index.asStrPtr();
            if (s) {
                // fast path: 純粋な10進整数文字列（Scratch のリスト
                // インデックスに使われる文字列はほぼこの形）。特殊名
                // は数字を含まないので先に走査しても結果は変わらない。
                // jsnum::toNumber の全 JS 構文解析を避け、numCache も
                // 充填して JIT の numState fast path に乗せる。
                uint32_t n = s->len;
                if (n >= 1 && n <= 10) {
                    const char16_t* d = s->data();
                    uint64_t v = 0;   // 10 桁は u32 を超え得る
                    bool digits = true;
                    for (uint32_t k = 0; k < n; ++k) {
                        char16_t c = d[k];
                        if (c < u'0' || c > u'9') { digits = false; break; }
                        v = v * 10 + uint64_t(c - u'0');
                    }
                    if (digits) {
                        s->publishNumCache(static_cast<double>(v), 1);
                        if (v < 1 || v > length) return -1;
                        return static_cast<int32_t>(v) - 1;
                    }
                }
                auto sv = s->view();
                if (sv == u"last") return static_cast<int32_t>(length) - 1;
                if (sv == u"random" || sv == u"any") {
                    if (length > 0)
                        return static_cast<int32_t>(
                            Rng::global().nextDouble() * length);
                    return -1;
                }
            }
        }
        // (+index || 0) | 0 — NaN/非数値は 0
        double d = numberOrNaNImpl(index);
        int32_t i = std::isnan(d) ? 0 : static_cast<int32_t>(d);
        if (i < 1 || i > static_cast<int32_t>(length)) return -1;
        return i - 1;
    }
    // number: index|0 (ToInt32、trunc)
    int32_t i = static_cast<int32_t>(index.asNumberUnchecked());
    if (i < 1 || i > static_cast<int32_t>(length)) return -1;
    return i - 1;
}

Rgba toRgbColorObject(Value v) {
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        if (s) {
            // 文字列は不変 — "#RRGGBB" パース結果を SStr 内にメモ
            // （utf8 変換アロケートを再実行しない）。
            // rgbState: 1=rgbCache 有効, 2='#' 始まりでない
            uint32_t state = s->loadRgbState();
            if (state == 1) {
                uint32_t c = s->loadRgbCache();
                return {int((c >> 16) & 0xFF), int((c >> 8) & 0xFF),
                        int(c & 0xFF), int((c >> 24) & 0xFF)};
            }
            if (state == 0) {
                if (s->len >= 1 && s->unitAt(0) == u'#') {
                    // Parse the 4/7-character hex form directly from the
                    // UTF-16 units. Building a UTF-8 std::string flattened
                    // fresh cons strings and allocated on every pen color.
                    Rgba out{0, 0, 0, 255};
                    if (s->len == 4 || s->len == 7) {
                        uint32_t parsed = 0;
                        bool ok = true;
                        for (uint32_t i = 1; i < s->len; ++i) {
                            const char16_t c = s->unitAt(i);
                            int d;
                            if (c >= u'0' && c <= u'9') d = int(c - u'0');
                            else if (c >= u'a' && c <= u'f')
                                d = int(c - u'a') + 10;
                            else if (c >= u'A' && c <= u'F')
                                d = int(c - u'A') + 10;
                            else { ok = false; break; }
                            parsed = (parsed << 4) | uint32_t(d);
                        }
                        if (ok) {
                            if (s->len == 7) {
                                out = Rgba{int((parsed >> 16) & 0xFF),
                                           int((parsed >> 8) & 0xFF),
                                           int(parsed & 0xFF), 255};
                            } else {
                                const int r = int((parsed >> 8) & 0xF);
                                const int g = int((parsed >> 4) & 0xF);
                                const int b = int(parsed & 0xF);
                                out = Rgba{(r << 4) | r, (g << 4) | g,
                                           (b << 4) | b, 255};
                            }
                        }
                    }
                    uint32_t packed = uint32_t(out.a) << 24 |
                                  uint32_t(out.r) << 16 |
                                  uint32_t(out.g) << 8 |
                                  uint32_t(out.b);
                    s->publishRgbCache(packed, 1);
                    return out;
                }
                s->publishRgbCache(0, 2);    // '#' 以外 → toNumber decimal 経路
            }
        }
    }
    double n = toNumber(v);
    return color::decimalToRgb(static_cast<int64_t>(n));
}

Rgb toRgbColorList(Value v) {
    Rgba c = toRgbColorObject(v);
    return {c.r, c.g, c.b};
}

} // namespace xyo::cast
