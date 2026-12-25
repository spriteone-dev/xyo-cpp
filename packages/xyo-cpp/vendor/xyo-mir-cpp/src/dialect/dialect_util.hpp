// xyo-mir: dialect 実装内だけで使う小さな共通部品。
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "xyo_mir/dialect_ir.hpp"

namespace xyo::mir::dialect {

/// op 名の固定集合。pass は op ごとに何度も性質を引くので、文字列全体を
/// ハッシュする unordered_set では引く側が律速になる。op 名は長さと末尾で
/// ほぼ区別できるため、それだけを混ぜた表を線形探索する。
class NameSet {
public:
    NameSet(std::initializer_list<std::string_view> names) {
        size_t cap = 16;
        while (cap < names.size() * 4) cap *= 2;
        slots_.resize(cap);
        for (std::string_view n : names) {
            size_t i = hash(n) & (cap - 1);
            while (!slots_[i].empty() && slots_[i] != n)
                i = (i + 1) & (cap - 1);
            slots_[i] = n;
        }
    }
    bool contains(std::string_view n) const {
        if (n.empty()) return false;
        const size_t mask = slots_.size() - 1;
        for (size_t i = hash(n) & mask; !slots_[i].empty(); i = (i + 1) & mask)
            if (slots_[i] == n) return true;
        return false;
    }

private:
    static size_t hash(std::string_view n) {
        uint64_t tail = 0;
        const size_t k = n.size() < 8 ? n.size() : 8;
        std::memcpy(&tail, n.data() + n.size() - k, k);
        const uint64_t h = (tail ^ n.size()) * 0x9E3779B97F4A7C15ull;
        return static_cast<size_t>(h >> 32);
    }
    std::vector<std::string_view> slots_;
};

/// op の集合。debugId が Module 内の連番なのでビット列で持つ。
class OpSet {
public:
    bool insert(const Op* op) {
        const size_t id = static_cast<size_t>(op->debugId);
        if (words_.size() <= id / 64) words_.resize(id / 64 + 1, 0);
        uint64_t& w = words_[id / 64];
        const uint64_t bit = uint64_t{1} << (id % 64);
        const bool fresh = (w & bit) == 0;
        w |= bit;
        return fresh;
    }
    size_t count(const Op* op) const {
        if (!op) return 0;
        const size_t id = static_cast<size_t>(op->debugId);
        return id / 64 < words_.size() ? (words_[id / 64] >> (id % 64)) & 1 : 0;
    }

private:
    std::vector<uint64_t> words_;
};

/// op ごとの使用数。
class UseCounts {
public:
    explicit UseCounts(Module& m);
    int operator[](const Op* op) const {
        const size_t id = static_cast<size_t>(op->debugId);
        return id < n_.size() ? n_[id] : 0;
    }

private:
    std::vector<int> n_;
};

/// block 以下の全 op を先行順で訪ねる（親 op → その region）。
template <typename Fn>
void visitOps(Block& b, Fn&& fn) {
    for (Op* op : b.ops) {
        fn(*op);
        for (auto& r : op->regions)
            if (r)
                for (auto& child : r->blocks) visitOps(*child, fn);
    }
}

inline UseCounts::UseCounts(Module& m) : n_(m.opIdLimit(), 0) {
    for (auto& f : m.functions())
        if (f.body)
            visitOps(*f.body, [&](Op& op) {
                for (const Value& v : op.operands)
                    if (v.op) ++n_[static_cast<size_t>(v.op->debugId)];
            });
}

} // namespace xyo::mir::dialect
