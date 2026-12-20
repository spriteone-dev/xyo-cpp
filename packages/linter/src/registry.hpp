#pragma once

#include "xyo_lint/issue.hpp"
#include "xyo_lint/metric.hpp"
#include <memory>
#include <vector>

namespace xyo::lint {

using FinderList = std::vector<std::unique_ptr<IssueFinder>>;
using MetricList = std::vector<std::unique_ptr<MetricExtractor>>;

void registerBugsPart1(FinderList& out);
void registerBugsPart2(FinderList& out);
void registerBugsPart3(FinderList& out);
void registerBugsPart4(FinderList& out);

void registerSmellsPart1(FinderList& out);
void registerSmellsPart2(FinderList& out);
void registerSmellsPart3(FinderList& out);
void registerSmellsPart4(FinderList& out);

void registerPerfumesPart1(FinderList& out);
void registerPerfumesPart2(FinderList& out);

void registerMetricsPart1(MetricList& out);
void registerMetricsPart2(MetricList& out);
void registerMetricsPart3(MetricList& out);

} // namespace xyo::lint
