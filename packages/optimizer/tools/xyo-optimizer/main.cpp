// xyo-optimizer: standalone SB3 static optimizer CLI.
// Subcommands: optimize / rewrite / minify (matching `xyo`).
// Exit codes: 0 success (incl. --help), 1 runtime error, 2 usage error.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "xyo_optimizer/sb3_minify.hpp"
#include "xyo_optimizer/sb3_rewrite.hpp"

namespace {

using xyo::optimizer::Sb3MinifyOptions;
using xyo::optimizer::Sb3MinifyResult;
using xyo::optimizer::Sb3RewriteOptions;
using xyo::optimizer::Sb3RewriteResult;

void printUsage(std::ostream& os) {
    os << "xyo-optimizer - standalone SB3 static optimizer (minify / rewrite / optimize)\n"
          "\n"
          "Usage:\n"
          "  xyo-optimizer optimize <in.sb3> [-o|--output out.sb3] [--report] [--aggressive]\n"
          "              [--no-minify] [--no-warp] [--no-inline-temps] [--no-inline-procs]\n"
          "              [--no-unroll] [--no-fold] [--no-recurrence]\n"
          "              [--warp-min N] [--unroll-non-warp] [--unroll-limit N]\n"
          "              [--unroll-body-limit N] [--inline-limit N] [--max-blocks N]\n"
          "      Strongest static optimizer: warp-ize, procedure inline, constant\n"
          "      folding, constant loop unroll, linear recurrence closed form,\n"
          "      temp inline and minify in one pass. Default output: <stem>.opt.sb3\n"
          "  xyo-optimizer rewrite <in.sb3> [-o|--output out.sb3] [--report]\n"
          "              [--no-warp] [--no-inline-temps] [--warp-min N]\n"
          "              [--minify] [--aggressive]\n"
          "      Semantics-preserving rewrite: warp-proc marking + temp inline.\n"
          "      Default output: <stem>.rw.sb3\n"
          "  xyo-optimizer minify <in.sb3> [-o|--output out.sb3] [--aggressive]\n"
          "              [--strip-comments] [--keep-ids] [--keep-assets]\n"
          "              [--keep-orphans] [--level N] [--store]\n"
          "      Shrink sb3 (zip deflate + block id compaction + dead asset drop).\n"
          "      Default output: <stem>.min.sb3\n"
          "\n"
          "Options:\n"
          "  -h, --help  Print help\n";
}

enum class ParseResult { Ok, Help, UsageError };

struct ParsedArgs {
    std::string input;
    std::string output;  // empty = default path
};

bool parseSizeValue(const std::string& s, size_t& out) {
    if (s.empty() || s[0] == '-') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    out = static_cast<size_t>(v);
    return true;
}

bool parseIntValue(const std::string& s, int& out) {
    if (s.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    out = static_cast<int>(v);
    return true;
}

/// 次のトークンが値として使えるか（フラグに見えるものは欠如扱い。
/// 数値オプションの負数だけは値として許す）。
bool hasValueToken(const std::vector<std::string>& argv, size_t i,
                   bool allowNegativeNumber) {
    if (i + 1 >= argv.size()) return false;
    const std::string& nxt = argv[i + 1];
    if (nxt.size() <= 1 || nxt[0] != '-') return true;
    if (allowNegativeNumber && nxt.size() > 1 && nxt[1] >= '0' && nxt[1] <= '9')
        return true;
    return false;
}

struct LongOpt {
    std::string_view name;
    std::string_view eqValue;  // "--flag=value" の value（無ければ空）
    bool hasEq = false;
    bool isLong = false;       // "--" 始まりか
};

LongOpt splitLong(const std::string& tok) {
    LongOpt o;
    o.isLong = tok.size() >= 2 && tok[0] == '-' && tok[1] == '-';
    if (!o.isLong) return o;
    const std::string_view body(tok.data() + 2, tok.size() - 2);
    const size_t eq = body.find('=');
    if (eq == std::string_view::npos) {
        o.name = body;
    } else {
        o.name = body.substr(0, eq);
        o.eqValue = body.substr(eq + 1);
        o.hasEq = true;
    }
    return o;
}

/// 値付きオプションの値を取得する。eqValue 優先、無ければ次トークン。
/// 失敗（値なし・数値不正）したら false。
bool takeValue(const std::vector<std::string>& argv, size_t& i, const LongOpt& opt,
               bool allowNegativeNumber, std::string& out) {
    if (opt.hasEq) {
        out = std::string(opt.eqValue);
        return true;
    }
    if (!hasValueToken(argv, i, allowNegativeNumber)) return false;
    out = argv[++i];
    return true;
}

bool takeSize(const std::vector<std::string>& argv, size_t& i, const LongOpt& opt,
              size_t& out) {
    std::string v;
    if (!takeValue(argv, i, opt, false, v)) return false;
    return parseSizeValue(v, out);
}

bool takeInt(const std::vector<std::string>& argv, size_t& i, const LongOpt& opt,
             bool allowNegative, int& out) {
    std::string v;
    if (!takeValue(argv, i, opt, allowNegative, v)) return false;
    return parseIntValue(v, out);
}

/// `-o value` / `-ovalue` / `-o=value` / `--output[=value]`。
/// 該当しなければ false（値なしエラーと区別するため consumed を返す）。
enum class OutputParse { NotOutput, Ok, Error };
OutputParse takeOutput(const std::vector<std::string>& argv, size_t& i,
                       const LongOpt& opt, const std::string& tok,
                       std::string& out) {
    if (opt.isLong && opt.name == "output") {
        if (!takeValue(argv, i, opt, false, out)) return OutputParse::Error;
        return OutputParse::Ok;
    }
    if (!opt.isLong && tok.size() >= 2 && tok[0] == '-' && tok[1] == 'o') {
        if (tok.size() > 2) {
            std::string_view rest(tok.data() + 2, tok.size() - 2);
            if (!rest.empty() && rest[0] == '=') rest.remove_prefix(1);
            out = std::string(rest);
            return out.empty() ? OutputParse::Error : OutputParse::Ok;
        }
        if (!hasValueToken(argv, i, false)) return OutputParse::Error;
        out = argv[++i];
        return OutputParse::Ok;
    }
    return OutputParse::NotOutput;
}

std::string stripSb3Suffix(const std::string& s) {
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".sb3") == 0)
        return s.substr(0, s.size() - 4);
    return s;
}

/// `xyo minify` の既定出力名: 拡張子の前に ".min" を挿入。
std::string defaultMinifiedPath(const std::string& in) {
    std::string s = in;
    const size_t slash = s.find_last_of("/\\");
    const size_t dot = s.find_last_of('.');
    if (dot != std::string::npos && dot > 0 &&
        (slash == std::string::npos || dot > slash) && dot + 1 < s.size()) {
        s.insert(dot, ".min");
    } else {
        s += ".min.sb3";
    }
    return s;
}

bool isHelpToken(const std::string& tok, const LongOpt& opt) {
    if (tok == "-h") return true;
    return opt.isLong && opt.name == "help" && !opt.hasEq;
}

/// 共通の走査: 位置引数は入力 1 つだけ。フラグ解釈は各サブコマンドの
/// コールバック（handleFlag が true なら処理済み）。
template <typename F>
ParseResult parseCommon(const std::vector<std::string>& argv, ParsedArgs& out,
                        F&& handleFlag) {
    bool endOpts = false;
    bool hasInput = false;
    for (size_t i = 2; i < argv.size(); ++i) {
        const std::string& tok = argv[i];
        if (!endOpts && tok == "--") {
            endOpts = true;
            continue;
        }
        if (!endOpts && tok.size() >= 2 && tok[0] == '-') {
            const LongOpt opt = splitLong(tok);
            if (isHelpToken(tok, opt)) return ParseResult::Help;
            if (handleFlag(argv, i, tok, opt, out)) continue;
            return ParseResult::UsageError;
        }
        if (hasInput) return ParseResult::UsageError;  // 余分な位置引数
        out.input = tok;
        hasInput = true;
    }
    if (!hasInput) return ParseResult::UsageError;
    return ParseResult::Ok;
}

int usageError() {
    printUsage(std::cerr);
    return 2;
}

int cmdOptimize(const std::vector<std::string>& argv) {
    Sb3RewriteOptions opt = xyo::optimizer::defaultOptimizeOptions();
    bool report = false;
    ParsedArgs pa;
    const ParseResult pr = parseCommon(
        argv, pa,
        [&](const std::vector<std::string>& a, size_t& i, const std::string& tok,
            const LongOpt& lo, ParsedArgs& o) -> bool {
            std::string out;
            const OutputParse op = takeOutput(a, i, lo, tok, out);
            if (op == OutputParse::Ok) { o.output = out; return true; }
            if (op == OutputParse::Error) return false;
            if (!lo.isLong || lo.hasEq) return false;
            if (lo.name == "report") { report = true; return true; }
            if (lo.name == "aggressive") { opt.minifyAggressive = true; opt.minify = true; return true; }
            if (lo.name == "no-minify") { opt.minify = false; return true; }
            if (lo.name == "no-warp") { opt.warp = false; return true; }
            if (lo.name == "no-inline-temps") { opt.inlineTemps = false; return true; }
            if (lo.name == "no-inline-procs") { opt.inlineProcedures = false; return true; }
            if (lo.name == "no-unroll") { opt.unrollLoops = false; return true; }
            if (lo.name == "no-fold") { opt.foldConstants = false; return true; }
            if (lo.name == "no-recurrence") { opt.optimizeRecurrences = false; return true; }
            if (lo.name == "unroll-non-warp") { opt.unrollNonWarp = true; return true; }
            if (lo.name == "warp-min") return takeSize(a, i, lo, opt.warpMinBlocks);
            if (lo.name == "unroll-limit") return takeSize(a, i, lo, opt.unrollLimit);
            if (lo.name == "unroll-body-limit") return takeSize(a, i, lo, opt.unrollBodyLimit);
            if (lo.name == "inline-limit") return takeSize(a, i, lo, opt.inlineLimitBlocks);
            if (lo.name == "max-blocks") return takeSize(a, i, lo, opt.maxBlocks);
            return false;
        });
    if (pr == ParseResult::Help) {
        printUsage(std::cout);
        return 0;
    }
    if (pr == ParseResult::UsageError) return usageError();
    const std::string out =
        pa.output.empty() ? stripSb3Suffix(pa.input) + ".opt.sb3" : pa.output;
    const Sb3RewriteResult r =
        xyo::optimizer::rewriteSb3File(pa.input.c_str(), out.c_str(), opt);
    if (!r.ok) {
        std::fprintf(stderr, "optimize failed: %s\n", r.error.c_str());
        return 1;
    }
    const auto& s = r.stats;
    std::printf("optimize: %s -> %s\n", pa.input.c_str(), out.c_str());
    std::printf("  procedures: %zu scanned, %zu warped, %zu inlined\n",
                s.procsScanned, s.procsWarped, s.procsInlined);
    std::printf("  loops unrolled: %zu, constants folded: %zu, recurrences: %zu, temps inlined: %zu\n",
                s.loopsUnrolled, s.foldOps, s.recurrencesOptimized, s.tempsInlined);
    std::printf("  blocks: %zu -> %zu\n", s.blocksBefore, s.blocksAfter);
    std::printf("  project.json: %zu -> %zu bytes, output: %zu bytes\n",
                s.projectJsonIn, s.projectJsonOut, s.outputBytes);
    if (report)
        for (const std::string& l : s.log) std::fprintf(stderr, "  %s\n", l.c_str());
    return 0;
}

int cmdRewrite(const std::vector<std::string>& argv) {
    Sb3RewriteOptions opt;
    bool report = false;
    ParsedArgs pa;
    const ParseResult pr = parseCommon(
        argv, pa,
        [&](const std::vector<std::string>& a, size_t& i, const std::string& tok,
            const LongOpt& lo, ParsedArgs& o) -> bool {
            std::string out;
            const OutputParse op = takeOutput(a, i, lo, tok, out);
            if (op == OutputParse::Ok) { o.output = out; return true; }
            if (op == OutputParse::Error) return false;
            if (!lo.isLong || lo.hasEq) return false;
            if (lo.name == "report") { report = true; return true; }
            if (lo.name == "no-warp") { opt.warp = false; return true; }
            if (lo.name == "no-inline-temps") { opt.inlineTemps = false; return true; }
            if (lo.name == "minify") { opt.minify = true; return true; }
            if (lo.name == "aggressive") {
                opt.minifyAggressive = true;
                opt.minify = true;
                return true;
            }
            if (lo.name == "warp-min") return takeSize(a, i, lo, opt.warpMinBlocks);
            return false;
        });
    if (pr == ParseResult::Help) {
        printUsage(std::cout);
        return 0;
    }
    if (pr == ParseResult::UsageError) return usageError();
    const std::string out =
        pa.output.empty() ? stripSb3Suffix(pa.input) + ".rw.sb3" : pa.output;
    const Sb3RewriteResult r =
        xyo::optimizer::rewriteSb3File(pa.input.c_str(), out.c_str(), opt);
    if (!r.ok) {
        std::fprintf(stderr, "rewrite failed: %s\n", r.error.c_str());
        return 1;
    }
    const auto& s = r.stats;
    std::printf("rewrite: %s -> %s\n", pa.input.c_str(), out.c_str());
    std::printf("  projects: %zu procedures scanned, %zu warp-ized\n",
                s.procsScanned, s.procsWarped);
    std::printf("  temps inlined: %zu\n", s.tempsInlined);
    std::printf("  project.json: %zu -> %zu bytes, output: %zu bytes\n",
                s.projectJsonIn, s.projectJsonOut, s.outputBytes);
    if (report)
        for (const std::string& l : s.log) std::fprintf(stderr, "  %s\n", l.c_str());
    return 0;
}

int cmdMinify(const std::vector<std::string>& argv) {
    Sb3MinifyOptions opt;
    ParsedArgs pa;
    const ParseResult pr = parseCommon(
        argv, pa,
        [&](const std::vector<std::string>& a, size_t& i, const std::string& tok,
            const LongOpt& lo, ParsedArgs& o) -> bool {
            std::string out;
            const OutputParse op = takeOutput(a, i, lo, tok, out);
            if (op == OutputParse::Ok) { o.output = out; return true; }
            if (op == OutputParse::Error) return false;
            if (!lo.isLong || lo.hasEq) return false;
            if (lo.name == "aggressive") { opt.dropUnusedVariables = true; return true; }
            if (lo.name == "strip-comments") { opt.stripComments = true; return true; }
            if (lo.name == "keep-ids") { opt.compactIds = false; return true; }
            if (lo.name == "keep-assets") { opt.dropUnusedAssets = false; return true; }
            if (lo.name == "keep-orphans") { opt.dropOrphanBlocks = false; return true; }
            if (lo.name == "store") { opt.level = 0; return true; }
            if (lo.name == "level") return takeInt(a, i, lo, true, opt.level);
            return false;
        });
    if (pr == ParseResult::Help) {
        printUsage(std::cout);
        return 0;
    }
    if (pr == ParseResult::UsageError) return usageError();
    if (opt.level < 0) opt.level = 0;
    if (opt.level > 9) opt.level = 9;
    const std::string out =
        pa.output.empty() ? defaultMinifiedPath(pa.input) : pa.output;
    const Sb3MinifyResult r =
        xyo::optimizer::minifySb3File(pa.input.c_str(), out.c_str(), opt);
    if (!r.ok) {
        std::fprintf(stderr, "minify failed: %s\n", r.error.c_str());
        return 1;
    }
    const auto& s = r.stats;
    const double pct = s.inputBytes
                           ? 100.0 * double(s.outputBytes) / double(s.inputBytes)
                           : 0.0;
    std::printf("minify: %s -> %s\n", pa.input.c_str(), out.c_str());
    std::printf("  size: %zu -> %zu bytes (%.1f%%)\n", s.inputBytes, s.outputBytes, pct);
    std::printf("  project.json: %zu -> %zu bytes\n", s.projectJsonIn, s.projectJsonOut);
    std::printf("  blocks: %zu -> %zu, comments: %zu -> %zu, variables: %zu -> %zu\n",
                s.blocksBefore, s.blocksAfter, s.commentsBefore, s.commentsAfter,
                s.variablesBefore, s.variablesAfter);
    std::printf("  assets: %zu -> %zu (dropped %zu, deduped %zu), zip: %zu compressed / %zu stored\n",
                s.assetsBefore, s.assetsAfter, s.assetsDropped, s.assetsDeduped,
                s.zipCompressed, s.zipStored);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv, argv + argc);
    if (argc < 2) return usageError();
    const std::string& cmd = args[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        printUsage(std::cout);
        return 0;
    }
    if (cmd == "optimize") return cmdOptimize(args);
    if (cmd == "rewrite") return cmdRewrite(args);
    if (cmd == "minify") return cmdMinify(args);
    std::fprintf(stderr, "xyo-optimizer: unknown command '%s'\n", cmd.c_str());
    return usageError();
}
