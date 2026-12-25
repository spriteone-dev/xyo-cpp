// コンパイル時の作業表用のハッシュ表（開番地法、削除なし）。
//
// lowering は SSA 値や op をキーにした小さな表を関数・ループごとに大量に
// 作る。std::map / std::unordered_map はノードごとに malloc するため、表の
// 管理だけで lowering 時間の 1 割以上を占めていた。
//
// 走査は提供しない。キーはポインタを含むので、走査順に依存した生成コードが
// 実行ごとに変わるのを防ぐ。順序が要る所は IR の並び順で回すこと。
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace xyo::native {

template<class K, class V, class Hash>
class FlatMap {
public:
    using value_type = std::pair<K, V>;
    using iterator = value_type*;
    using const_iterator = const value_type*;

    iterator end() { return nullptr; }
    const_iterator end() const { return nullptr; }

    /// 次に要素が増えるまで有効。
    iterator find(const K& k) {
        const uint32_t i = lookup(k);
        return i ? &items_[i - 1] : nullptr;
    }
    const_iterator find(const K& k) const {
        const uint32_t i = lookup(k);
        return i ? &items_[i - 1] : nullptr;
    }
    size_t count(const K& k) const { return lookup(k) ? 1 : 0; }

    /// 次に要素が増えるまで有効。
    V& operator[](const K& k) { return insert(k, V{}).first->second; }
    void emplace(const K& k, V v) { insert(k, std::move(v)); }

    bool empty() const { return items_.empty(); }
    size_t size() const { return items_.size(); }
    void clear() {
        // 大きく育った表を小さなループで使い回しても、消す手間は前回の
        // 要素数で済ませる。
        for (const value_type& e : items_) {
            size_t at = Hash{}(e.first) & mask();
            while (index_[at]) {
                index_[at] = 0;
                at = (at + 1) & mask();
            }
        }
        items_.clear();
    }

private:
    size_t mask() const { return index_.size() - 1; }

    uint32_t lookup(const K& k) const {
        if (items_.empty()) return 0;
        for (size_t at = Hash{}(k) & mask();; at = (at + 1) & mask()) {
            const uint32_t i = index_[at];
            if (i == 0 || items_[i - 1].first == k) return i;
        }
    }

    std::pair<iterator, bool> insert(const K& k, V v) {
        if (const uint32_t i = lookup(k)) return {&items_[i - 1], false};
        if ((items_.size() + 1) * 2 > index_.size()) grow();
        items_.emplace_back(k, std::move(v));
        place(k, static_cast<uint32_t>(items_.size()));
        return {&items_.back(), true};
    }
    void place(const K& k, uint32_t i) {
        size_t at = Hash{}(k) & mask();
        while (index_[at]) at = (at + 1) & mask();
        index_[at] = i;
    }
    void grow() {
        index_.assign(index_.empty() ? 32 : index_.size() * 2, 0);
        for (size_t i = 0; i < items_.size(); ++i)
            place(items_[i].first, static_cast<uint32_t>(i + 1));
    }

    std::vector<value_type> items_;
    std::vector<uint32_t> index_; // items_ の添字 + 1。0 は空き
};

inline size_t hashPointer(const void* p) {
    // 下位ビットは整列で常に 0 なので、上位まで混ぜてから使う。
    const uint64_t h =
        (reinterpret_cast<uintptr_t>(p) >> 4) * 0x9E3779B97F4A7C15ull;
    return static_cast<size_t>(h >> 32);
}

struct PointerHash {
    size_t operator()(const void* p) const { return hashPointer(p); }
};

} // namespace xyo::native
