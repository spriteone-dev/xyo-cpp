#include "xyo_lint/linter.hpp"
#include "registry.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace xyo::lint {

namespace {

const FinderList& allFinders() {
    static const FinderList finders = [] {
        FinderList list;
        registerBugsPart1(list);
        registerBugsPart2(list);
        registerBugsPart3(list);
        registerBugsPart4(list);
        registerSmellsPart1(list);
        registerSmellsPart2(list);
        registerSmellsPart3(list);
        registerSmellsPart4(list);
        registerPerfumesPart1(list);
        registerPerfumesPart2(list);
        return list;
    }();
    return finders;
}

const MetricList& allMetrics() {
    static const MetricList metrics = [] {
        MetricList list;
        registerMetricsPart1(list);
        registerMetricsPart2(list);
        registerMetricsPart3(list);
        return list;
    }();
    return metrics;
}

std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string csvEscape(const std::string& s) {
    bool needsQuote = s.find_first_of(",\"\n\r") != std::string::npos;
    if (!needsQuote) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out += "\"";
    return out;
}

} // namespace

LintResult lintProgram(const Program& program, const LintOptions& options) {
    LintResult res;
    auto tokens = splitCsv(options.detectors.empty() ? "all" : options.detectors);
    std::unordered_set<std::string> selectedNames;
    bool wantAll = false, wantBugs = false, wantSmells = false, wantPerfumes = false;

    for (const auto& tok : tokens) {
        if (tok == "all") wantAll = true;
        else if (tok == "default") { wantBugs = true; wantSmells = true; }
        else if (tok == "bugs") wantBugs = true;
        else if (tok == "smells") wantSmells = true;
        else if (tok == "perfumes") wantPerfumes = true;
        else selectedNames.insert(tok);
    }

    for (const auto& f : allFinders()) {
        bool run = wantAll ||
                   (wantBugs && f->issueType() == IssueType::Bug) ||
                   (wantSmells && f->issueType() == IssueType::Smell) ||
                   (wantPerfumes && f->issueType() == IssueType::Perfume) ||
                   selectedNames.count(f->name()) > 0;
        if (!run) continue;
        f->check(program, res.issues, options.ignoreLooseBlocks);
    }

    for (const auto& iss : res.issues) {
        switch (iss.type) {
            case IssueType::Bug: res.bugCount++; break;
            case IssueType::Smell: res.smellCount++; break;
            case IssueType::Perfume: res.perfumeCount++; break;
        }
    }
    return res;
}

std::vector<MetricResult> extractMetrics(const Program& program, const MetricOptions& options) {
    std::vector<MetricResult> res;
    auto tokens = splitCsv(options.metrics.empty() ? "all" : options.metrics);
    bool wantAll = false;
    std::unordered_set<std::string> selected;
    for (const auto& tok : tokens) {
        if (tok == "all") wantAll = true;
        else selected.insert(tok);
    }
    for (const auto& m : allMetrics()) {
        if (!wantAll && selected.count(m->name()) == 0) continue;
        res.push_back(MetricResult{m->name(), m->calculate(program)});
    }
    return res;
}

std::vector<std::string> listFinders(const std::string& group) {
    std::vector<std::string> out;
    for (const auto& f : allFinders()) {
        if (group == "all" ||
            (group == "bugs" && f->issueType() == IssueType::Bug) ||
            (group == "smells" && f->issueType() == IssueType::Smell) ||
            (group == "perfumes" && f->issueType() == IssueType::Perfume)) {
            out.push_back(f->name());
        }
    }
    return out;
}

std::vector<std::string> listMetrics() {
    std::vector<std::string> out;
    for (const auto& m : allMetrics()) {
        out.push_back(m->name());
    }
    return out;
}

std::string formatIssuesConsole(const Program& program, const LintResult& result) {
    std::ostringstream oss;
    oss << "Project: " << (program.name.empty() ? "<unnamed>" : program.name) << "\n";
    oss << "Issues: " << result.issues.size()
        << " (bugs=" << result.bugCount
        << ", smells=" << result.smellCount
        << ", perfumes=" << result.perfumeCount << ")\n";
    for (const auto& iss : result.issues) {
        oss << "  [" << issueTypeToString(iss.type) << "] "
            << iss.finderName << " (" << iss.actorName;
        if (!iss.blockId.empty()) oss << ":" << iss.blockId;
        oss << ")";
        if (!iss.hint.empty()) oss << " - " << iss.hint;
        oss << "\n";
    }
    return oss.str();
}

std::string formatIssuesJson(const Program& program, const LintResult& result) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"project\": \"" << jsonEscape(program.name) << "\",\n";
    oss << "  \"summary\": {\"total\": " << result.issues.size()
        << ", \"bugs\": " << result.bugCount
        << ", \"smells\": " << result.smellCount
        << ", \"perfumes\": " << result.perfumeCount << "},\n";
    oss << "  \"issues\": [\n";
    for (size_t i = 0; i < result.issues.size(); ++i) {
        const auto& iss = result.issues[i];
        oss << "    {\"finder\": \"" << jsonEscape(iss.finderName)
            << "\", \"type\": \"" << issueTypeToString(iss.type)
            << "\", \"severity\": \"" << issueSeverityToString(iss.severity)
            << "\", \"sprite\": \"" << jsonEscape(iss.actorName)
            << "\", \"script\": \"" << jsonEscape(iss.scriptId)
            << "\", \"block\": \"" << jsonEscape(iss.blockId)
            << "\", \"hint\": \"" << jsonEscape(iss.hint) << "\"}";
        if (i + 1 < result.issues.size()) oss << ",";
        oss << "\n";
    }
    oss << "  ]\n}\n";
    return oss.str();
}

std::string formatIssuesCsv(const Program& program, const LintResult& result) {
    std::ostringstream oss;
    oss << "project,finder,type,severity,sprite,script,block,hint\n";
    for (const auto& iss : result.issues) {
        oss << csvEscape(program.name) << ","
            << csvEscape(iss.finderName) << ","
            << issueTypeToString(iss.type) << ","
            << issueSeverityToString(iss.severity) << ","
            << csvEscape(iss.actorName) << ","
            << csvEscape(iss.scriptId) << ","
            << csvEscape(iss.blockId) << ","
            << csvEscape(iss.hint) << "\n";
    }
    return oss.str();
}

std::string formatMetricsConsole(const Program& program, const std::vector<MetricResult>& results) {
    std::ostringstream oss;
    oss << "Project: " << (program.name.empty() ? "<unnamed>" : program.name) << "\n";
    for (const auto& m : results) {
        oss << "  " << m.name << ": " << std::setprecision(6) << m.value << "\n";
    }
    return oss.str();
}

std::string formatMetricsJson(const Program& program, const std::vector<MetricResult>& results) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"project\": \"" << jsonEscape(program.name) << "\",\n";
    oss << "  \"metrics\": {\n";
    for (size_t i = 0; i < results.size(); ++i) {
        oss << "    \"" << jsonEscape(results[i].name) << "\": " << std::setprecision(10) << results[i].value;
        if (i + 1 < results.size()) oss << ",";
        oss << "\n";
    }
    oss << "  }\n}\n";
    return oss.str();
}

std::string formatMetricsCsv(const Program& program, const std::vector<MetricResult>& results) {
    std::ostringstream oss;
    oss << "project";
    for (const auto& m : results) oss << "," << csvEscape(m.name);
    oss << "\n" << csvEscape(program.name);
    for (const auto& m : results) oss << "," << std::setprecision(10) << m.value;
    oss << "\n";
    return oss.str();
}

} // namespace xyo::lint
