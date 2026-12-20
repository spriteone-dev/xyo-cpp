#pragma once

#include "xyo_lint/ast.hpp"
#include <memory>
#include <string>
#include <vector>

namespace xyo::lint {

enum class IssueType {
    Bug,
    Smell,
    Perfume
};

enum class IssueSeverity {
    Low,
    Medium,
    High
};

inline const char* issueTypeToString(IssueType t) {
    switch (t) {
        case IssueType::Bug: return "BUG";
        case IssueType::Smell: return "SMELL";
        case IssueType::Perfume: return "PERFUME";
    }
    return "UNKNOWN";
}

inline const char* issueSeverityToString(IssueSeverity s) {
    switch (s) {
        case IssueSeverity::Low: return "LOW";
        case IssueSeverity::Medium: return "MEDIUM";
        case IssueSeverity::High: return "HIGH";
    }
    return "MEDIUM";
}

struct Issue {
    std::string finderName;
    IssueType type = IssueType::Bug;
    IssueSeverity severity = IssueSeverity::Medium;
    std::string actorName;
    std::string scriptId;
    std::string blockId;
    std::string hint;
};

class IssueFinder {
public:
    virtual ~IssueFinder() = default;

    /// LitterBox canonical finder name (snake_case, e.g. "endless_recursion")
    virtual std::string name() const = 0;

    /// Issue category (Bug / Smell / Perfume)
    virtual IssueType issueType() const = 0;

    /// Default severity
    virtual IssueSeverity defaultSeverity() const { return IssueSeverity::Medium; }

    /// Run analysis on program and append findings to `out`.
    virtual void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks = false) const = 0;
};

} // namespace xyo::lint
