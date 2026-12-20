#pragma once

#include "xyo_lint/ast.hpp"
#include "xyo_lint/issue.hpp"
#include "xyo_lint/metric.hpp"
#include <string>
#include <vector>

namespace xyo::lint {

struct LintOptions {
    /// Comma-separated finder names or groups: "all", "default", "bugs", "smells", "perfumes"
    std::string detectors = "all";
    bool ignoreLooseBlocks = false;
};

struct LintResult {
    std::vector<Issue> issues;
    int bugCount = 0;
    int smellCount = 0;
    int perfumeCount = 0;
};

struct MetricOptions {
    /// Comma-separated metric names or "all"
    std::string metrics = "all";
};

/// Run selected issue finders on a parsed Program.
LintResult lintProgram(const Program& program, const LintOptions& options = {});

/// Run selected metric extractors on a parsed Program.
std::vector<MetricResult> extractMetrics(const Program& program, const MetricOptions& options = {});

/// List all registered finder names (optionally filtered by group: "all", "bugs", "smells", "perfumes").
std::vector<std::string> listFinders(const std::string& group = "all");

/// List all registered metric names.
std::vector<std::string> listMetrics();

/// Output formatters (LitterBox-compatible JSON, CSV, and human-readable console).
std::string formatIssuesConsole(const Program& program, const LintResult& result);
std::string formatIssuesJson(const Program& program, const LintResult& result);
std::string formatIssuesCsv(const Program& program, const LintResult& result);

std::string formatMetricsConsole(const Program& program, const std::vector<MetricResult>& results);
std::string formatMetricsJson(const Program& program, const std::vector<MetricResult>& results);
std::string formatMetricsCsv(const Program& program, const std::vector<MetricResult>& results);

} // namespace xyo::lint
