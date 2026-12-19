// xyo-mir: standalone CLI (port of src/cli.rs + src/main.rs).
// Subcommands: lower / opt / print / verify / deps.
// Exit codes: 0 success (incl. --help), 1 runtime error, 2 usage error.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "xyo_mir/deps.hpp"
#include "xyo_mir/json.hpp"
#include "xyo_mir/lower_sb3.hpp"
#include "xyo_mir/mir.hpp"
#include "xyo_mir/opt.hpp"
#include "xyo_mir/printer.hpp"
#include "xyo_mir/sb3_parser.hpp"
#include "xyo_mir/verifier.hpp"

namespace {

using xyo::mir::JsonValue;
using xyo::mir::Module;

void printUsage(std::ostream& os) {
    os << "xyo-mir - Pure Scratch Structured SSA IR toolkit (parser / lower / opt / printer)\n"
          "\n"
          "Usage: xyo-mir <COMMAND>\n"
          "\n"
          "Commands:\n"
          "  lower   Parse .sb3 / project.json and lower to IR (JSON or human-readable text).\n"
          "  opt     Run optimization layers on a MIR JSON (or .sb3 / project.json).\n"
          "  print   Pretty-print a MIR JSON (or .sb3 / project.json) in human-readable form.\n"
          "  verify  Verify a MIR JSON (or .sb3 / project.json).\n"
          "  deps    Analyze script memory dependencies & parallel execution groups (JSON or Graphviz DOT).\n"
          "  help    Print this message or the help of the given subcommand(s)\n"
          "\n"
          "Usage:\n"
          "  xyo-mir lower <INPUT> [-o|--output <PATH>] [--format json|text] [--opt]\n"
          "  xyo-mir opt <INPUT> [-o|--output <PATH>] [--format json|text]\n"
          "  xyo-mir print <INPUT> [--opt]\n"
          "  xyo-mir verify <INPUT>\n"
          "  xyo-mir deps <INPUT> [--dot]\n"
          "\n"
          "Options:\n"
          "  -h, --help  Print help\n";
}

enum class OutFormat { Json, Text };

struct SubArgs {
    std::string input;
    bool hasInput = false;
    std::optional<std::string> output;
    OutFormat format = OutFormat::Text;
    bool opt = false;
    bool dot = false;
};

struct SubSpec {
    bool allowOutput = false;
    bool allowFormat = false;
    bool allowOpt = false;
    bool allowDot = false;
    OutFormat defaultFormat = OutFormat::Text;
};

enum class ParseResult { Ok, Help, UsageError };

bool nextValueMissing(const std::vector<std::string>& argv, size_t i) {
    if (i + 1 >= argv.size()) return true;
    const std::string& nxt = argv[i + 1];
    return nxt.size() > 1 && nxt.front() == '-';
}

ParseResult parseSubArgs(const std::vector<std::string>& argv, const SubSpec& spec,
                         SubArgs& out) {
    out.format = spec.defaultFormat;
    bool endOpts = false;
    for (size_t i = 2; i < argv.size(); ++i) {
        const std::string& tok = argv[i];
        if (!endOpts && tok == "--") {
            endOpts = true;
            continue;
        }
        if (!endOpts && tok.size() >= 2 && tok[0] == '-' && tok[1] == '-') {
            std::string_view body(tok.data() + 2, tok.size() - 2);
            std::optional<std::string_view> eqVal;
            std::string_view name = body;
            const size_t eq = body.find('=');
            if (eq != std::string_view::npos) {
                name = body.substr(0, eq);
                eqVal = body.substr(eq + 1);
            }
            if (name == "help" && !eqVal.has_value()) return ParseResult::Help;
            if (name == "output" && spec.allowOutput) {
                if (eqVal.has_value()) {
                    out.output = std::string(*eqVal);
                } else {
                    if (nextValueMissing(argv, i)) return ParseResult::UsageError;
                    out.output = argv[++i];
                }
                continue;
            }
            if (name == "format" && spec.allowFormat) {
                std::string_view val;
                if (eqVal.has_value()) {
                    val = *eqVal;
                } else {
                    if (nextValueMissing(argv, i)) return ParseResult::UsageError;
                    val = argv[++i];
                }
                if (val == "json") out.format = OutFormat::Json;
                else if (val == "text") out.format = OutFormat::Text;
                else return ParseResult::UsageError;
                continue;
            }
            if (name == "opt" && spec.allowOpt && !eqVal.has_value()) {
                out.opt = true;
                continue;
            }
            if (name == "dot" && spec.allowDot && !eqVal.has_value()) {
                out.dot = true;
                continue;
            }
            return ParseResult::UsageError;
        }
        if (!endOpts && tok.size() > 1 && tok.front() == '-') {
            if (tok == "-h") return ParseResult::Help;
            if (tok.size() >= 2 && tok[1] == 'o' && spec.allowOutput) {
                if (tok.size() > 2) {
                    out.output = tok.substr(2);
                } else {
                    if (nextValueMissing(argv, i)) return ParseResult::UsageError;
                    out.output = argv[++i];
                }
                continue;
            }
            return ParseResult::UsageError;
        }
        if (out.hasInput) return ParseResult::UsageError;
        out.input = tok;
        out.hasInput = true;
    }
    if (!out.hasInput) return ParseResult::UsageError;
    return ParseResult::Ok;
}

int usageError() {
    printUsage(std::cerr);
    return 2;
}

int runtimeError(const std::string& msg) {
    std::cerr << msg << '\n';
    return 1;
}

std::string errOr(const std::string& err, const std::string& fallback) {
    return err.empty() ? fallback : err;
}

bool hasSb3Extension(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    const std::string_view base =
        slash == std::string::npos ? std::string_view(path)
                                   : std::string_view(path).substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0) return false;
    return base.substr(dot + 1) == "sb3";
}

bool readFileText(const std::string& path, std::string& out) {
    std::error_code ec;
    if (std::filesystem::is_directory(std::filesystem::path(path), ec)) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

bool lowerFromSb3(const std::string& path, Module& out, std::string& err) {
    std::string perr;
    std::optional<xyo::mir::Sb3Project> project = xyo::mir::parseSb3File(path, &perr);
    if (!project.has_value()) {
        err = errOr(perr, "failed to parse " + path);
        return false;
    }
    std::string lerr;
    std::optional<Module> module = xyo::mir::lowerProject(*project, &lerr);
    if (!module.has_value()) {
        err = errOr(lerr, "failed to lower " + path);
        return false;
    }
    out = std::move(*module);
    return true;
}

// Rust load_module: .sb3 -> parse+lower; else attempt MIR JSON, fallback parse+lower.
bool loadModule(const std::string& path, Module& out, std::string& err) {
    if (hasSb3Extension(path)) return lowerFromSb3(path, out, err);
    std::string text;
    if (!readFileText(path, text)) {
        err = "failed to read " + path;
        return false;
    }
    JsonValue json = xyo::mir::jsonParse(text);
    Module module;
    std::string merr;
    if (xyo::mir::moduleFromJson(json, module, &merr)) {
        out = std::move(module);
        return true;
    }
    return lowerFromSb3(path, out, err);
}

bool verifyOrReport(const Module& module) {
    const xyo::mir::VerifyResult result = xyo::mir::verifyModule(module);
    if (result.ok()) return true;
    if (result.errors.empty()) {
        std::cerr << "verification failed\n";
    } else {
        for (const xyo::mir::VerifyError& e : result.errors) {
            std::cerr << (e.message.empty() ? std::string("verification failed") : e.message)
                      << '\n';
        }
    }
    return false;
}

std::string renderModule(const Module& module, OutFormat format) {
    if (format == OutFormat::Json) {
        return xyo::mir::jsonStringifyPretty(xyo::mir::moduleToJson(module));
    }
    return xyo::mir::printModule(module);
}

bool writeRendered(const std::string& rendered, const std::optional<std::string>& output,
                   std::string& err) {
    if (!output.has_value()) {
        std::cout << rendered << '\n';
        std::cout.flush();
        if (!std::cout) {
            err = "failed to write stdout";
            return false;
        }
        return true;
    }
    std::ofstream out(*output, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "failed to write " + *output;
        return false;
    }
    out << rendered;
    out.flush();
    if (!out) {
        err = "failed to write " + *output;
        return false;
    }
    return true;
}

int runLower(const SubArgs& args) {
    Module module;
    std::string err;
    if (!lowerFromSb3(args.input, module, err)) return runtimeError(err);
    if (args.opt) xyo::mir::opt::optimizeModule(module);
    if (!verifyOrReport(module)) return 1;
    const std::string rendered = renderModule(module, args.format);
    if (!writeRendered(rendered, args.output, err)) return runtimeError(err);
    return 0;
}

int runOpt(const SubArgs& args) {
    Module module;
    std::string err;
    if (!loadModule(args.input, module, err)) return runtimeError(err);
    const xyo::mir::opt::OptStats stats = xyo::mir::opt::optimizeModule(module);
    if (!verifyOrReport(module)) return 1;
    const std::string rendered = renderModule(module, args.format);
    if (!writeRendered(rendered, args.output, err)) return runtimeError(err);
    std::cerr << "opt stats: " << xyo::mir::opt::formatOptStats(stats) << '\n';
    return 0;
}

int runPrint(const SubArgs& args) {
    Module module;
    std::string err;
    if (!loadModule(args.input, module, err)) return runtimeError(err);
    if (args.opt) xyo::mir::opt::optimizeModule(module);
    if (!verifyOrReport(module)) return 1;
    std::cout << xyo::mir::printModule(module) << '\n';
    std::cout.flush();
    if (!std::cout) return runtimeError("failed to write stdout");
    return 0;
}

int runVerify(const SubArgs& args) {
    Module module;
    std::string err;
    if (!loadModule(args.input, module, err)) return runtimeError(err);
    if (!verifyOrReport(module)) return 1;
    std::cout << "ok: " << module.name << " (" << module.targets.size() << " targets)\n";
    std::cout.flush();
    if (!std::cout) return runtimeError("failed to write stdout");
    return 0;
}

int runDeps(const SubArgs& args) {
    Module module;
    std::string err;
    if (!loadModule(args.input, module, err)) return runtimeError(err);
    xyo::mir::opt::optimizeModule(module);
    const xyo::mir::analysis::DependencyGraph graph =
        xyo::mir::analysis::analyzeDependencies(module);
    if (args.dot) {
        std::cout << graph.toDot() << '\n';
    } else {
        std::cout << xyo::mir::jsonStringifyPretty(
                         xyo::mir::analysis::dependencyGraphToJson(graph))
                  << '\n';
    }
    std::cout.flush();
    if (!std::cout) return runtimeError("failed to write stdout");
    return 0;
}

bool isSubcommand(const std::string& s) {
    return s == "lower" || s == "opt" || s == "print" || s == "verify" || s == "deps";
}

} // namespace

int main(int argc, char* argv[]) {
    const std::vector<std::string> args(argv, argv + argc);
    if (args.size() < 2) return usageError();

    const std::string& cmd = args[1];
    if (cmd == "--help" || cmd == "-h") {
        printUsage(std::cout);
        return 0;
    }
    if (cmd == "help") {
        if (args.size() == 2) {
            printUsage(std::cout);
            return 0;
        }
        if (args.size() == 3 && isSubcommand(args[2])) {
            printUsage(std::cout);
            return 0;
        }
        return usageError();
    }
    if (!isSubcommand(cmd)) return usageError();

    SubSpec spec;
    if (cmd == "lower") {
        spec.allowOutput = true;
        spec.allowFormat = true;
        spec.allowOpt = true;
        spec.defaultFormat = OutFormat::Text;
    } else if (cmd == "opt") {
        spec.allowOutput = true;
        spec.allowFormat = true;
        spec.defaultFormat = OutFormat::Json;
    } else if (cmd == "print") {
        spec.allowOpt = true;
    } else if (cmd == "deps") {
        spec.allowDot = true;
    }

    SubArgs sub;
    const ParseResult parsed = parseSubArgs(args, spec, sub);
    if (parsed == ParseResult::Help) {
        printUsage(std::cout);
        return 0;
    }
    if (parsed == ParseResult::UsageError) return usageError();

    if (cmd == "lower") return runLower(sub);
    if (cmd == "opt") return runOpt(sub);
    if (cmd == "print") return runPrint(sub);
    if (cmd == "verify") return runVerify(sub);
    return runDeps(sub);
}
