// xyo-mir: MIR verifier（Rust `src/ir/verifier.rs` の移植）。
#pragma once

#include <string>
#include <vector>

#include "xyo_mir/mir.hpp"

namespace xyo::mir {

enum class VerifyErrorKind {
    UnsupportedVersion,
    DuplicateValue,
    UndefinedValue,
    TypeMismatch,
    InvalidVar,
    InvalidList,
    InvalidString,
    ArityMismatch,
    UnexpectedYield,
};

struct VerifyError {
    VerifyErrorKind kind = VerifyErrorKind::UnsupportedVersion;
    std::string message;

    bool operator==(const VerifyError& o) const {
        return kind == o.kind && message == o.message;
    }
    bool operator!=(const VerifyError& o) const { return !(*this == o); }
};

struct VerifyResult {
    bool ok() const { return errors.empty(); }
    std::vector<VerifyError> errors;
};

/// モジュール全体を検証する。Rust `verify_module` と同じチェックを行い、
/// 発見したエラーを `errors` へ順序どおりに蓄積する（先頭のエラーは
/// Rust 版が最初に返すものと一致する）。
VerifyResult verifyModule(const Module& module);

} // namespace xyo::mir
