#pragma once

#include "xyo_lint/ast.hpp"
#include <string>
#include <vector>

namespace xyo::lint {

struct MetricResult {
    std::string name;
    double value = 0.0;
};

class MetricExtractor {
public:
    virtual ~MetricExtractor() = default;

    /// LitterBox canonical metric name (snake_case, e.g. "block_count")
    virtual std::string name() const = 0;

    /// Compute metric value for the given program.
    virtual double calculate(const Program& program) const = 0;
};

} // namespace xyo::lint
