// Included after lower_native_internal.hpp by the comparison and string emitters.
#pragma once
#include "lower_native_internal.hpp"

namespace xyo::native::ascii {
inline const SStr* literal(const mlir::Value& v) {
    if (!v.op || v.op->name != "xyo.const") return nullptr;
    auto* bits = v.op->attr("bits");
    if (!bits || !bits->isInt()) return nullptr;
    Value c{uint64_t(bits->i)};
    return c.isString() ? c.asStrPtr() : nullptr;
}
inline int lower(int c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

// For a literal haystack whose ASCII case-insensitive character set is a
// single range, a one-unit needle needs only an unsigned bounds test. Expand
// case pairs first, so a range spanning punctuation cannot acquire extra hits.
struct Range { int first, last; };
inline std::optional<Range> singleRange(const mlir::Value& hay) {
    const SStr* s = literal(hay);
    if (!s || !s->len || s->len > 512 || s->isComposite()) return {};
    bool seen[128]{};
    for (uint32_t i = 0; i < s->len; ++i) {
        const char16_t c = s->unitAt(i); // Do not materialize a Latin-1 body in the compiler.
        if (c >= 128) return {};
        seen[lower(c)] = true;
    }
    Range r{128, -1};
    for (int c = 0; c < 128; ++c) {
        if (!seen[lower(c)]) continue;
        if (r.last == -1) r.first = c;
        else if (r.last + 1 != c) return {};
        r.last = c;
    }
    return r;
}

// rax: tagged input -> ASCII unit. Only flat, single-unit strings are
// accepted. Cases such as the Kelvin sign lowercasing to 'k' require the
// existing Unicode comparison/search helper, not an ASCII mismatch.
inline void loadUnit(Emitter& e, Emitter::Label slow) {
    e.movRR(Reg::r8, Reg::rax);
    e.shrImm(Reg::r8, 48);
    e.cmpImm(Reg::r8, int32_t(val::kTagStr >> 48));
    e.jcc(Cond::ne, slow);
    e.movImm64(Reg::r9, int64_t(val::kPtrMask));
    e.andRR(Reg::rax, Reg::r9);
    e.jcc(Cond::e, slow);
    e.movMR32(Reg::r8, Reg::rax, offsetof(SStr, len));
    e.cmpImm(Reg::r8, 1);
    e.jcc(Cond::ne, slow);
    e.movMR32(Reg::r8, Reg::rax, offsetof(SStr, flags));
    e.testImm(Reg::r8, SStr::kConsFlag | SStr::kAppendFlag);
    e.jcc(Cond::ne, slow);
    auto latin = e.newLabel(), loaded = e.newLabel();
    e.testImm(Reg::r8, SStr::kLatin1Flag);
    e.jcc(Cond::ne, latin);
    e.movZX16MR(Reg::rax, Reg::rax, sizeof(SStr));
    e.jmp(loaded);
    e.bind(latin);
    e.movMR8(Reg::rax, Reg::rax, sizeof(SStr));
    e.bind(loaded);
    e.cmpImm(Reg::rax, 128);
    e.jcc(Cond::ae, slow);
}
} // namespace xyo::native::ascii
