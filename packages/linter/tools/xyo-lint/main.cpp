#include "xyo_lint/linter.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr const char* kVersion = "0.1.0";

enum class Command {
    Check,
    Stats,
    List
};

enum class OutputFormat {
    Console,
    Json,
    Csv
};

struct CliOptions {
    Command command = Command::Check;
    std::string detectors = "all";
    std::string metrics = "all";
    OutputFormat format = OutputFormat::Console;
    std::string output;
    bool ignoreLooseBlocks = false;
};

void printError(const std::string& message) {
    std::cerr << "xyo-lint: " << message << "\n";
}

void printUsageHint() {
    std::cerr << "Try 'xyo-lint --help' for more information.\n";
}

const char* helpText() {
    return
        "xyo-lint 0.1.0 - Scratch project linter\n"
        "\n"
        "Usage:\n"
        "  xyo-lint [options] <path...>              Check projects (same as 'check')\n"
        "  xyo-lint check [options] <path...>        Find bugs, smells, and perfumes\n"
        "  xyo-lint stats [options] <path...>        Extract project metrics\n"
        "  xyo-lint metrics [options] <path...>      Alias for 'stats'\n"
        "  xyo-lint list [group]                     List available finders or metrics\n"
        "  xyo-lint -h | --help                      Show this help\n"
        "  xyo-lint -v | --version                   Show version\n"
        "\n"
        "Input paths:\n"
        "  Accepts .sb3 or .json projects. Directories are searched recursively\n"
        "  for .sb3 and .json files.\n"
        "\n"
        "List groups:\n"
        "  all (default), bugs, smells, perfumes, metrics\n"
        "\n"
        "Options:\n"
        "  -d, --detectors <list>    Finders to run (default: all)\n"
        "                            all, default, bugs, smells, perfumes, or a\n"
        "                            comma-separated list of finder names\n"
        "  -m, --metrics <list>      Metrics to extract (default: all)\n"
        "                            all or a comma-separated list of metric names\n"
        "  -f, --format <format>     Output format: console (default), json, csv\n"
        "  -o, --output <file>       Write output to <file> (default: stdout)\n"
        "      --ignore-loose-blocks Ignore loose blocks when checking\n"
        "  -h, --help                Show this help\n"
        "  -v, --version             Show version\n";
}

std::vector<std::string> splitList(const std::string& value) {
    std::vector<std::string> tokens;
    std::string current;

    auto flush = [&]() {
        if (!current.empty()) {
            tokens.push_back(current);
            current.clear();
        }
    };

    for (unsigned char ch : value) {
        if (ch == ',') {
            flush();
        } else if (!std::isspace(ch)) {
            current.push_back(static_cast<char>(ch));
        }
    }
    flush();
    return tokens;
}

bool validateDetectors(const std::string& detectors, std::string& error) {
    const auto known = xyo::lint::listFinders("all");
    const std::set<std::string> knownSet(known.begin(), known.end());

    for (const auto& token : splitList(detectors)) {
        if (token == "all" || token == "default" || token == "bugs" ||
            token == "smells" || token == "perfumes") {
            continue;
        }
        if (knownSet.count(token) == 0) {
            error = "unknown detector '" + token + "'";
            return false;
        }
    }
    return true;
}

bool validateMetrics(const std::string& metrics, std::string& error) {
    const auto known = xyo::lint::listMetrics();
    const std::set<std::string> knownSet(known.begin(), known.end());

    for (const auto& token : splitList(metrics)) {
        if (token == "all") continue;
        if (knownSet.count(token) == 0) {
            error = "unknown metric '" + token + "'";
            return false;
        }
    }
    return true;
}

bool parseOutputFormat(const std::string& value, OutputFormat& format) {
    if (value == "console") {
        format = OutputFormat::Console;
        return true;
    }
    if (value == "json") {
        format = OutputFormat::Json;
        return true;
    }
    if (value == "csv") {
        format = OutputFormat::Csv;
        return true;
    }
    return false;
}

bool hasProjectExtension(const fs::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".sb3" || ext == ".json";
}

std::string pathKey(const fs::path& path) {
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(path, ec);
    if (!ec) return canonical.generic_string();
    return path.lexically_normal().generic_string();
}

void collectFiles(const std::vector<std::string>& inputs,
                  std::vector<std::string>& files,
                  bool& hadError) {
    std::set<std::string> seen;

    auto addFile = [&](const fs::path& path) {
        std::string key = pathKey(path);
        if (seen.insert(key).second) {
            files.push_back(path.generic_string());
        }
    };

    for (const auto& input : inputs) {
        fs::path path(input);
        std::error_code ec;
        fs::file_status status = fs::status(path, ec);
        if (ec) {
            printError("cannot access '" + input + "': " + ec.message());
            hadError = true;
            continue;
        }
        if (!fs::exists(status)) {
            printError("path not found: " + input);
            hadError = true;
            continue;
        }

        if (fs::is_regular_file(status)) {
            addFile(path);
            continue;
        }

        if (fs::is_directory(status)) {
            ec.clear();
            fs::recursive_directory_iterator it(
                path, fs::directory_options::skip_permission_denied, ec);
            fs::recursive_directory_iterator end;
            if (ec) {
                printError("cannot read directory '" + input + "': " + ec.message());
                hadError = true;
                continue;
            }

            std::vector<fs::path> discovered;
            while (!ec && it != end) {
                std::error_code entryEc;
                const fs::directory_entry& entry = *it;
                if (entry.is_regular_file(entryEc) && !entryEc &&
                    hasProjectExtension(entry.path())) {
                    discovered.push_back(entry.path());
                }
                it.increment(ec);
            }
            if (ec) {
                printError("error reading directory '" + input + "': " + ec.message());
                hadError = true;
            }

            std::sort(discovered.begin(), discovered.end(),
                      [](const fs::path& a, const fs::path& b) {
                          return a.generic_string() < b.generic_string();
                      });
            for (const auto& entryPath : discovered) {
                addFile(entryPath);
            }
            continue;
        }

        printError("unsupported input path: " + input);
        hadError = true;
    }
}

std::string buildListing(const std::string& group) {
    std::ostringstream out;

    if (group == "all") {
        auto appendSection = [&out](const std::string& title,
                                    const std::vector<std::string>& names) {
            out << title << " (" << names.size() << "):\n";
            for (const auto& name : names) {
                out << "  " << name << "\n";
            }
        };
        appendSection("Bugs", xyo::lint::listFinders("bugs"));
        appendSection("Smells", xyo::lint::listFinders("smells"));
        appendSection("Perfumes", xyo::lint::listFinders("perfumes"));
        appendSection("Metrics", xyo::lint::listMetrics());
        return out.str();
    }

    if (group == "metrics") {
        for (const auto& name : xyo::lint::listMetrics()) {
            out << name << "\n";
        }
        return out.str();
    }

    for (const auto& name : xyo::lint::listFinders(group)) {
        out << name << "\n";
    }
    return out.str();
}

std::string indentJsonChunk(const std::string& chunk) {
    size_t end = chunk.size();
    while (end > 0 && (chunk[end - 1] == '\n' || chunk[end - 1] == '\r')) {
        --end;
    }

    std::string out;
    size_t pos = 0;
    while (pos < end) {
        size_t nl = chunk.find('\n', pos);
        if (nl == std::string::npos || nl > end) nl = end;
        out += "  ";
        out.append(chunk, pos, nl - pos);
        if (nl < end) out += "\n";
        pos = (nl < end) ? nl + 1 : end;
    }
    return out;
}

std::string combineChunks(const std::vector<std::string>& chunks,
                          OutputFormat format) {
    if (chunks.empty()) return {};
    if (chunks.size() == 1) return chunks[0];

    if (format == OutputFormat::Console) {
        std::string out;
        for (size_t i = 0; i < chunks.size(); ++i) {
            if (i > 0) out += "\n";
            out += chunks[i];
            if (!out.empty() && out.back() != '\n') out += '\n';
        }
        return out;
    }

    if (format == OutputFormat::Csv) {
        std::string out = chunks[0];
        for (size_t i = 1; i < chunks.size(); ++i) {
            size_t nl = chunks[i].find('\n');
            if (nl != std::string::npos) {
                out += chunks[i].substr(nl + 1);
            } else {
                out += chunks[i];
            }
        }
        return out;
    }

    // Multiple JSON documents are wrapped in an array so the output stays valid JSON.
    std::string out = "[\n";
    for (size_t i = 0; i < chunks.size(); ++i) {
        out += indentJsonChunk(chunks[i]);
        if (i + 1 < chunks.size()) out += ",";
        out += "\n";
    }
    out += "]\n";
    return out;
}

bool writeOutput(const std::string& outputPath, const std::string& content) {
    if (outputPath.empty() || outputPath == "-") {
        std::cout.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!std::cout) {
            printError("failed to write to stdout");
            return false;
        }
        return true;
    }

    std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        printError("cannot open output file '" + outputPath + "' for writing");
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) {
        printError("failed to write output file '" + outputPath + "'");
        return false;
    }
    out.close();
    if (out.fail()) {
        printError("failed to close output file '" + outputPath + "'");
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(argc > 1 ? static_cast<size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    CliOptions options;
    std::vector<std::string> positionals;
    bool commandSeen = false;
    bool endOfOptions = false;
    std::string cliError;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];

        if (!endOfOptions && arg == "--") {
            endOfOptions = true;
            continue;
        }

        if (!endOfOptions && arg.size() > 1 && arg[0] == '-') {
            if (arg == "-h" || arg == "--help") {
                std::cout << helpText();
                return 0;
            }
            if (arg == "-v" || arg == "--version") {
                std::cout << "xyo-lint " << kVersion << "\n";
                return 0;
            }
            if (arg == "--ignore-loose-blocks") {
                options.ignoreLooseBlocks = true;
                continue;
            }

            auto takeValue = [&](const std::string& shortOpt,
                                 const std::string& longOpt,
                                 std::string& value,
                                 bool& matched) -> bool {
                matched = false;
                if (arg == shortOpt || arg == longOpt) {
                    matched = true;
                    if (i + 1 >= args.size()) {
                        cliError = "option '" + arg + "' requires a value";
                        return false;
                    }
                    value = args[++i];
                    return true;
                }
                const std::string longPrefix = longOpt + "=";
                if (arg.rfind(longPrefix, 0) == 0) {
                    matched = true;
                    value = arg.substr(longPrefix.size());
                    return true;
                }
                if (arg.size() > shortOpt.size() &&
                    arg.rfind(shortOpt, 0) == 0) {
                    matched = true;
                    value = arg.substr(shortOpt.size());
                    return true;
                }
                return true;
            };

            bool matched = false;
            if (!takeValue("-d", "--detectors", options.detectors, matched)) {
                printError(cliError);
                printUsageHint();
                return 1;
            }
            if (matched) continue;

            if (!takeValue("-m", "--metrics", options.metrics, matched)) {
                printError(cliError);
                printUsageHint();
                return 1;
            }
            if (matched) continue;

            std::string formatValue;
            if (!takeValue("-f", "--format", formatValue, matched)) {
                printError(cliError);
                printUsageHint();
                return 1;
            }
            if (matched) {
                if (!parseOutputFormat(formatValue, options.format)) {
                    printError("unknown format '" + formatValue +
                               "' (expected console, json, or csv)");
                    return 1;
                }
                continue;
            }

            if (!takeValue("-o", "--output", options.output, matched)) {
                printError(cliError);
                printUsageHint();
                return 1;
            }
            if (matched) continue;

            printError("unknown option: " + arg);
            printUsageHint();
            return 1;
        }

        if (!commandSeen) {
            commandSeen = true;
            if (arg == "check") {
                options.command = Command::Check;
                continue;
            }
            if (arg == "stats" || arg == "metrics") {
                options.command = Command::Stats;
                continue;
            }
            if (arg == "list") {
                options.command = Command::List;
                continue;
            }
            // No explicit subcommand: treat this path as an implicit 'check'.
            options.command = Command::Check;
        }
        positionals.push_back(arg);
    }

    if (options.command == Command::List) {
        if (positionals.size() > 1) {
            printError("list accepts at most one group argument");
            printUsageHint();
            return 1;
        }
        const std::string group = positionals.empty() ? "all" : positionals[0];
        if (group != "all" && group != "bugs" && group != "smells" &&
            group != "perfumes" && group != "metrics") {
            printError("unknown list group '" + group +
                       "' (expected bugs, smells, perfumes, metrics, or all)");
            return 1;
        }
        if (!writeOutput(options.output, buildListing(group))) {
            return 1;
        }
        return 0;
    }

    if (positionals.empty()) {
        printError("missing input path(s)");
        printUsageHint();
        return 1;
    }

    if (options.command == Command::Check) {
        if (!validateDetectors(options.detectors, cliError)) {
            printError(cliError);
            return 1;
        }
    } else {
        if (!validateMetrics(options.metrics, cliError)) {
            printError(cliError);
            return 1;
        }
    }

    std::vector<std::string> files;
    bool hadError = false;
    collectFiles(positionals, files, hadError);

    if (files.empty()) {
        if (!hadError) {
            std::cerr << "xyo-lint: no .sb3 or .json files found\n";
        }
        return hadError ? 1 : 0;
    }

    std::vector<std::string> chunks;
    chunks.reserve(files.size());

    for (const auto& file : files) {
        xyo::lint::Program program;
        std::string loadError;
        if (!xyo::lint::loadProgramFromFile(file, program, &loadError)) {
            printError(file + ": " +
                       (loadError.empty() ? std::string("failed to load project")
                                          : loadError));
            hadError = true;
            continue;
        }

        if (options.command == Command::Check) {
            xyo::lint::LintOptions lintOptions;
            lintOptions.detectors = options.detectors;
            lintOptions.ignoreLooseBlocks = options.ignoreLooseBlocks;
            xyo::lint::LintResult result =
                xyo::lint::lintProgram(program, lintOptions);

            switch (options.format) {
                case OutputFormat::Console:
                    chunks.push_back(xyo::lint::formatIssuesConsole(program, result));
                    break;
                case OutputFormat::Json:
                    chunks.push_back(xyo::lint::formatIssuesJson(program, result));
                    break;
                case OutputFormat::Csv:
                    chunks.push_back(xyo::lint::formatIssuesCsv(program, result));
                    break;
            }
        } else {
            xyo::lint::MetricOptions metricOptions;
            metricOptions.metrics = options.metrics;
            auto results = xyo::lint::extractMetrics(program, metricOptions);

            switch (options.format) {
                case OutputFormat::Console:
                    chunks.push_back(xyo::lint::formatMetricsConsole(program, results));
                    break;
                case OutputFormat::Json:
                    chunks.push_back(xyo::lint::formatMetricsJson(program, results));
                    break;
                case OutputFormat::Csv:
                    chunks.push_back(xyo::lint::formatMetricsCsv(program, results));
                    break;
            }
        }
    }

    if (!chunks.empty()) {
        std::string combined = combineChunks(chunks, options.format);
        if (!writeOutput(options.output, combined)) {
            return 1;
        }
    }

    return hadError ? 1 : 0;
}
