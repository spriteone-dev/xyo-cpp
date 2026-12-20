// Transactional bridge from live Scratch scalar Variables to portable
// raw NaN-boxed external slots. The owner Target must remain alive/rooted,
// and no scheduler yield or GC pointer relocation is permitted while active.
// Scratch Values are copied, not referenced from the generated machine code.
#pragma once

#include "../model/target.hpp"
#include "../core/cast.hpp"
#include "scratch_numeric_kernel.hpp"
#include <unordered_set>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <utility>

namespace xyo::ir {

class ScratchNumericSlots {
public:
    explicit ScratchNumericSlots(
            std::vector<Variable*> variables,
            const std::vector<uint8_t>* writableSlots = nullptr)
        : variables_(std::move(variables)) {
        coerceInputs_ = writableSlots != nullptr;
        trackWrites_ = writableSlots != nullptr;
        logicalSize_ = variables_.size();
        if (writableSlots) {
            if (writableSlots->size() != variables_.size()) return;
            writable_ = *writableSlots;
        } else {
            writable_.assign(variables_.size(), 1);
        }
        const size_t storageSize = logicalSize_ * (trackWrites_ ? 2 : 1);
        original_.reserve(logicalSize_);
        inputNumeric_.reserve(logicalSize_);
        staged_.reserve(storageSize);
        std::unordered_set<Variable*> seen;
        for (Variable* variable : variables_) {
            uint64_t numericBits = 0;
            if (!validScalarBinding(variable) ||
                !seen.insert(variable).second ||
                !numericInputBits(variable->value, numericBits)) {
                valid_ = false;
                original_.clear();
                inputNumeric_.clear();
                staged_.clear();
                return;
            }
            original_.push_back(variable->value.bits);
            inputNumeric_.push_back(numericBits);
            staged_.push_back(numericBits);
        }
        if (trackWrites_) staged_.resize(logicalSize_ * 2, 0);
        valid_ = true;
    }
    ScratchNumericSlots(Target& owner,
                        const std::vector<std::string>& slotIds,
                        const std::vector<uint8_t>* writableSlots = nullptr)
        : ScratchNumericSlots(resolve(owner, slotIds), writableSlots) {
        owner_ = &owner;
        slotIds_ = slotIds;
        if (valid_) {
            bindingStamp_ = owner.variableBindingStamp();
            bindingStampValid_ = true;
        }
    }

    ScratchNumericSlots(const ScratchNumericSlots&) = delete;
    ScratchNumericSlots& operator=(const ScratchNumericSlots&) = delete;

    // Reuse the same buffers at the next scheduler slice. Rebind IDs before
    // reading any borrowed Variable*, because a Scratch target may have
    // replaced or erased them since the preceding yield.
    bool refresh() {
        if (!owner_ || slotIds_.size() != variables_.size() ||
            original_.size() != variables_.size() ||
            inputNumeric_.size() != variables_.size() ||
            staged_.size() != variables_.size() * (trackWrites_ ? 2 : 1) ||
            writable_.size() != variables_.size())
            return false;
        valid_ = false;
        committed_ = false;
        const auto stamp = owner_->variableBindingStamp();
        const bool bindingsUnchanged = bindingStampValid_ &&
                                       stamp == bindingStamp_;
        for (size_t i = 0; i < variables_.size(); ++i) {
            // The epoch check MUST happen before the pointer is read:
            // erase+recreate may reuse its old address (ABA).
            Variable* variable = bindingsUnchanged
                ? variables_[i] : owner_->lookupVariableById(slotIds_[i]);
            uint64_t numericBits = 0;
            if (!validScalarBinding(variable) ||
                !numericInputBits(variable->value, numericBits))
                return false;
            if (!bindingsUnchanged) {
                for (size_t j = 0; j < i; ++j)
                    if (variables_[j] == variable) return false;
                variables_[i] = variable;
            }
            original_[i] = variable->value.bits;
            inputNumeric_[i] = numericBits;
            staged_[i] = numericBits;
        }
        if (trackWrites_)
            std::fill(staged_.begin() + logicalSize_, staged_.end(), 0);
        bindingStamp_ = stamp;
        bindingStampValid_ = true;
        valid_ = true;
        return true;
    }

    bool valid() const { return valid_; }
    size_t size() const { return logicalSize_; }
    uint64_t* data() { return valid_ ? staged_.data() : nullptr; }
    const std::vector<uint64_t>& bits() const { return staged_; }

    // All checks precede all writes, so a type change or failed compiled
    // segment never publishes half a transaction.
    bool commit() {
        if (!valid_ || committed_) return false;
        // Invalidate a transaction BEFORE dereferencing any cached pointer
        // when either local variables or a stage-global binding changed.
        // Unrelated structural changes fail conservatively, then refresh
        // rebinds the IDs on the following scheduler slice.
        if (owner_ && (!bindingStampValid_ ||
                       owner_->variableBindingStamp() != bindingStamp_))
            return false;
        for (size_t i = 0; i < variables_.size(); ++i) {
            const auto* variable = variables_[i];
            if (!validScalarBinding(variable) ||
                variable->value.bits != original_[i] ||
                !Value{staged_[i]}.isNumber())
                return false;
            const bool dirty = !trackWrites_ ||
                staged_[logicalSize_ + i] != 0 ||
                staged_[i] != inputNumeric_[i];
            // A slot with no executed store must remain untouched. This check
            // is normally redundant for correct generated code, but keeps an
            // ABI violation from publishing an unobserved write.
            if (!dirty && staged_[i] != inputNumeric_[i]) return false;
            if (!writable_[i] && dirty) return false;
        }
        for (size_t i = 0; i < variables_.size(); ++i) {
            const bool dirty = !trackWrites_ ||
                staged_[logicalSize_ + i] != 0 ||
                staged_[i] != inputNumeric_[i];
            if (!writable_[i] || !dirty) continue;
            auto* variable = variables_[i];
            // Preserve signed zero, infinities and finite doubles, but
            // ensure any NaN is published using the canonical Scratch tag.
            const Value candidate{staged_[i]};
            variable->value = Value::numCanonical(
                candidate.asNumberUnchecked());
            variable->observeValueType(variable->value);
        }
        committed_ = true;
        return true;
    }

    // Faster commit for the scheduler's trusted generated numeric runner.
    // refresh() immediately precedes a synchronous, side-effect-free slice;
    // no Scratch binding or scalar value can change in between. External
    // mutations are still observed by the next refresh(). The strict commit
    // above remains the generic transactional API and detects even hostile
    // test callbacks that mutate a Variable while the slice is in flight.
    bool commitTrustedNumeric() {
        if (!valid_ || committed_) return false;
        for (size_t i = 0; i < variables_.size(); ++i) {
            if (!Value{staged_[i]}.isNumber()) return false;
            const bool dirty = !trackWrites_ ||
                staged_[logicalSize_ + i] != 0 ||
                staged_[i] != inputNumeric_[i];
            if (!dirty && staged_[i] != inputNumeric_[i]) return false;
            if (!writable_[i] && dirty) return false;
        }
        for (size_t i = 0; i < variables_.size(); ++i) {
            const bool dirty = !trackWrites_ ||
                staged_[logicalSize_ + i] != 0 ||
                staged_[i] != inputNumeric_[i];
            if (!writable_[i] || !dirty) continue;
            auto* variable = variables_[i];
            const Value candidate{staged_[i]};
            variable->value = Value::numCanonical(
                candidate.asNumberUnchecked());
            variable->observeValueType(variable->value);
        }
        committed_ = true;
        return true;
    }

private:
    static std::vector<Variable*> resolve(
            Target& owner, const std::vector<std::string>& slotIds) {
        std::vector<Variable*> result;
        result.reserve(slotIds.size());
        for (const auto& id : slotIds)
            result.push_back(id.empty() ? nullptr : owner.lookupVariableById(id));
        return result;
    }
    static bool validScalarBinding(const Variable* variable) {
        return variable && variable->type == Variable::kScalarType &&
               !variable->isCloud;
    }
    bool numericInputBits(Value value, uint64_t& result) const {
        if (value.isNumber()) {
            result = value.bits;
            return true;
        }
        // Numeric-looking strings and booleans are exactly the non-number
        // values Scratch comparison classifies as numeric operands. Accepting
        // only those preserves equality semantics; a lexical-zero string such
        // as "" is not equivalent to numeric zero in Scratch equality.
        double number = 0.0;
        if (!coerceInputs_ || !cast::numericCompareOperand(value, number))
            return false;
        result = Value::numCanonical(number).bits;
        return true;
    }

    std::vector<Variable*> variables_;
    Target* owner_ = nullptr;
    std::vector<std::string> slotIds_;
    std::vector<uint64_t> original_;
    // Numeric interpretation of original_. For a non-number Scratch input
    // this is the exact cast::toNumber result used by numeric operators.
    std::vector<uint64_t> inputNumeric_;
    std::vector<uint64_t> staged_;
    std::vector<uint8_t> writable_;
    size_t logicalSize_ = 0;
    Target::VariableBindingStamp bindingStamp_{};
    bool bindingStampValid_ = false;
    bool coerceInputs_ = false;
    bool trackWrites_ = false;
    bool valid_ = false;
    bool committed_ = false;
};

// Integration point for either native LLVM (i64* argument) or WASM
// (copy in/out of an i64[] linear-memory snapshot). The callback executes
// synchronously and returns false on bailout; no variable write occurs until
// both the callback and all commit-time guards succeed.
template <typename Runner>
bool invokeNumericKernel(Target& target,
                         const std::vector<std::string>& slotIds,
                         Runner&& runner) {
    ScratchNumericSlots snapshot(target, slotIds);
    if (!snapshot.valid()) return false;
    if (!std::forward<Runner>(runner)(snapshot.data(), snapshot.size()))
        return false;
    return snapshot.commit();
}

// The strongly typed runtime entrypoint rejects any kernel that would
// skip Scratch scheduler checkpoints. It is deliberately separate from the
// lower-level slot-only callback used by numeric ABI unit tests.
template <typename Runner>
bool invokeNumericKernel(Target& target,
                         const ScratchNumericKernel& kernel,
                         Runner&& runner) {
    if (kernel.requiresLoopScheduler ||
        !kernel.executable.yieldBoundaries.empty() ||
        !kernel.executable.externalValueSlots ||
        !verifyExecutable(kernel.executable))
        return false;
    const std::vector<uint8_t> writable = numericWritableSlots(kernel);
    ScratchNumericSlots snapshot(target, kernel.slotIds, &writable);
    if (!snapshot.valid()) return false;
    if (!std::forward<Runner>(runner)(snapshot.data(), snapshot.size()))
        return false;
    return snapshot.commit();
}

} // namespace xyo::ir
