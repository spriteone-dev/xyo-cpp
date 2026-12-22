// xyo-mir: プラグイン拡張ブロック仕様（Rust `src/ir/ext.rs` の移植）。
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xyo_mir/types.hpp"

namespace xyo::mir {

struct ExtBlockSpec {
    /// Full Scratch opcode, e.g. "music_playNoteForBeats".
    std::string opcode;
    /// Ordered input names to lower into ExtCall args.
    std::vector<std::string> inputNames;
    /// Ordered field names to capture into ExtCall fields.
    std::vector<std::string> fieldNames;
    /// Result type for reporter blocks (nullopt for statement blocks).
    std::optional<std::pair<ValType, TypeMask>> resultType;
    /// Static side-effect classification.
    EffectMask effects{};

    bool operator==(const ExtBlockSpec& o) const {
        return opcode == o.opcode && inputNames == o.inputNames &&
               fieldNames == o.fieldNames && resultType == o.resultType &&
               effects == o.effects;
    }
    bool operator!=(const ExtBlockSpec& o) const { return !(*this == o); }
};

class ExtensionRegistry {
public:
    ExtensionRegistry() = default;

    void registerSpec(const ExtBlockSpec& spec) { specs_[spec.opcode] = spec; }
    void registerSpec(ExtBlockSpec&& spec) {
        std::string key = spec.opcode;
        specs_[std::move(key)] = std::move(spec);
    }
    void addSpec(const ExtBlockSpec& spec) { registerSpec(spec); }
    void add(const ExtBlockSpec& spec) { registerSpec(spec); }
    void insert(const ExtBlockSpec& spec) { registerSpec(spec); }

    const ExtBlockSpec* get(std::string_view opcode) const {
        auto it = specs_.find(std::string(opcode));
        return it == specs_.end() ? nullptr : &it->second;
    }
    const ExtBlockSpec* lookup(std::string_view opcode) const { return get(opcode); }
    const ExtBlockSpec* find(std::string_view opcode) const { return get(opcode); }
    bool contains(std::string_view opcode) const { return get(opcode) != nullptr; }

    bool isEmpty() const { return specs_.empty(); }
    bool is_empty() const { return specs_.empty(); }
    std::size_t size() const { return specs_.size(); }
    std::size_t len() const { return specs_.size(); }
    void clear() { specs_.clear(); }
    const std::unordered_map<std::string, ExtBlockSpec>& specs() const { return specs_; }

    bool operator==(const ExtensionRegistry& o) const { return specs_ == o.specs_; }

private:
    std::unordered_map<std::string, ExtBlockSpec> specs_;
};

} // namespace xyo::mir
