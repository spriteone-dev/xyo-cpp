// xyo-fmt: TurboWarp「きれいにする+」(Clean up Blocks +) 互換 CLI。
#include "xyo_fmt/sb3_format.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

void printUsage() {
    std::fprintf(stderr,
        "xyo-fmt - TurboWarp Clean up Blocks+ compatible Scratch .sb3 formatter\n"
        "\n"
        "Usage:\n"
        "  xyo-fmt <input.sb3|project.json> [-o <output>] [options]\n"
        "\n"
        "Options:\n"
        "  -o, --output <path>       Output file path (default: <input>.fmt.sb3 or .fmt.json)\n"
        "  -i, --in-place            Overwrite input file in place\n"
        "  --check                   Check if already formatted (exit 0 if clean, 1 if changes needed)\n"
        "  --json                    Treat input as raw project.json instead of .sb3\n"
        "  --mode <columns|single|category>\n"
        "                            Layout mode (default: columns = TurboWarp Clean up Blocks+)\n"
        "  --grid <px>               Grid snap size in px (default: 40, 0 to disable)\n"
        "  --col-gap <px>            Horizontal gap between columns (default: 64)\n"
        "  --row-gap <px>            Vertical gap between scripts (default: 48)\n"
        "  --delete-orphans          Remove orphaned top-level non-hat blocks\n"
        "  --delete-unused-procs     Remove unused custom block definitions\n"
        "  --no-shift-comments       Do not shift attached comments with moved scripts\n"
        "  --align-floating-comments Align unattached workspace comments into a column\n"
        "  --store                   Do not deflate-compress output .sb3\n"
        "  --level <0-9>             Deflate compression level (default: 6)\n"
        "  -q, --quiet               Suppress summary output\n"
        "  -h, --help                Show this help\n");
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.substr(s.size() - suffix.size()) == suffix;
}

std::string defaultOutputPath(const std::string& inPath, bool isJson) {
    if (isJson) {
        if (endsWith(inPath, ".json")) {
            return inPath.substr(0, inPath.size() - 5) + ".fmt.json";
        }
        return inPath + ".fmt.json";
    }
    if (endsWith(inPath, ".sb3")) {
        return inPath.substr(0, inPath.size() - 4) + ".fmt.sb3";
    }
    return inPath + ".fmt.sb3";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return 2;
    }

    std::string inPath;
    std::string outPath;
    bool inPlace = false;
    bool checkOnly = false;
    bool forceJson = false;
    bool quiet = false;
    xyo::fmt::FormatOptions opts;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            printUsage();
            return 0;
        } else if ((arg == "-o" || arg == "--output") && i + 1 < argc) {
            outPath = argv[++i];
        } else if (arg == "-i" || arg == "--in-place") {
            inPlace = true;
        } else if (arg == "--check") {
            checkOnly = true;
        } else if (arg == "--json") {
            forceJson = true;
        } else if (arg == "--mode" && i + 1 < argc) {
            std::string_view m(argv[++i]);
            if (m == "columns") opts.mode = xyo::fmt::LayoutMode::Columns;
            else if (m == "single") opts.mode = xyo::fmt::LayoutMode::SingleColumn;
            else if (m == "category") opts.mode = xyo::fmt::LayoutMode::ByCategory;
            else {
                std::fprintf(stderr, "xyo-fmt: unknown mode '%s'\n", argv[i]);
                return 2;
            }
        } else if (arg == "--grid" && i + 1 < argc) {
            opts.gridSize = std::atof(argv[++i]);
        } else if (arg == "--col-gap" && i + 1 < argc) {
            opts.columnGap = std::atof(argv[++i]);
        } else if (arg == "--row-gap" && i + 1 < argc) {
            opts.rowGap = std::atof(argv[++i]);
        } else if (arg == "--delete-orphans") {
            opts.deleteOrphans = true;
        } else if (arg == "--delete-unused-procs") {
            opts.deleteUnusedProcedures = true;
        } else if (arg == "--no-shift-comments") {
            opts.shiftAttachedComments = false;
        } else if (arg == "--align-floating-comments") {
            opts.alignFloatingComments = true;
        } else if (arg == "--store") {
            opts.compress = false;
        } else if (arg == "--level" && i + 1 < argc) {
            opts.compressLevel = std::atoi(argv[++i]);
        } else if (arg == "-q" || arg == "--quiet") {
            quiet = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "xyo-fmt: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (inPath.empty()) {
            inPath = std::string(arg);
        } else {
            std::fprintf(stderr, "xyo-fmt: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }

    if (inPath.empty()) {
        std::fprintf(stderr, "xyo-fmt: missing input file\n");
        return 2;
    }

    const bool isJson = forceJson || endsWith(inPath, ".json");
    const char* writeTarget = nullptr;
    if (!checkOnly) {
        if (inPlace) {
            outPath = inPath;
        } else if (outPath.empty()) {
            outPath = defaultOutputPath(inPath, isJson);
        }
        writeTarget = outPath.c_str();
    }

    xyo::fmt::FormatStats stats;
    if (isJson) {
        auto res = xyo::fmt::formatProjectJsonFile(inPath.c_str(), writeTarget, opts);
        if (!res.ok) {
            std::fprintf(stderr, "xyo-fmt: error: %s\n", res.error.c_str());
            return 1;
        }
        stats = std::move(res.stats);
    } else {
        auto res = xyo::fmt::formatSb3File(inPath.c_str(), writeTarget, opts);
        if (!res.ok) {
            std::fprintf(stderr, "xyo-fmt: error: %s\n", res.error.c_str());
            return 1;
        }
        stats = std::move(res.stats);
    }

    if (!quiet) {
        std::fprintf(stdout,
            "xyo-fmt: %zu targets, %zu scripts (%zu moved), %zu columns, %zu comments shifted",
            stats.targetsProcessed, stats.scriptsTotal, stats.scriptsMoved,
            stats.columnsTotal, stats.commentsShifted);
        if (stats.orphansDeleted > 0) {
            std::fprintf(stdout, ", %zu orphans deleted", stats.orphansDeleted);
        }
        if (stats.unusedProcsDeleted > 0) {
            std::fprintf(stdout, ", %zu unused procs deleted", stats.unusedProcsDeleted);
        }
        std::fprintf(stdout, "\n");
    }

    if (checkOnly) {
        return stats.changed ? 1 : 0;
    }
    return 0;
}
