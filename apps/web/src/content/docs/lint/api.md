---
title: API Reference
description: C++20 library API for xyo::lint — loading, analysis, finders, metrics, AST helpers, and formatters.
---

`xyo-lint` is a C++20 static library: CMake target `xyo_lint` with alias `xyo::lint`. The single namespace is `xyo::lint`. Public headers live under `packages/linter/include/xyo_lint/`:

| Header | Contents |
| --- | --- |
| `xyo_lint/ast.hpp` | `Program`, `Target`, `Block`, `Input`, `Field`, `Mutation`, `Variable`, `ScratchList`, `Costume`, `Sound`, `ProcedureInfo`, classification/traversal/evaluation helpers, loading/parsing functions. |
| `xyo_lint/issue.hpp` | `Issue`, `IssueType`, `IssueSeverity`, `IssueFinder`, and string conversion helpers. |
| `xyo_lint/metric.hpp` | `MetricResult`, `MetricExtractor`. |
| `xyo_lint/linter.hpp` | Umbrella header including all three headers; `LintOptions`, `LintResult`, `MetricOptions`, analysis, listing, and formatting functions. |

The library uses `-fno-exceptions -fno-rtti` by default (`XYO_LINT_NO_EXCEPTIONS=ON`). Errors are reported through return values (`false` plus an optional error string), never exceptions.

## Linking

Standalone build:

```sh
cmake -S packages/linter -B packages/linter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build packages/linter/build -j
```

From another CMake project:

```cmake
add_subdirectory(path/to/packages/linter)
target_link_libraries(my_app PRIVATE xyo::lint)
```

The standalone build adds `../xyo-mir` automatically if `xyo::mir` is not already defined, disabling mir's CLI and tests. The only dependency is `xyo::mir` (JSON and ZIP readers) — no LLVM, VM, GC, or renderer.

### CMake options

| Option | Default | Meaning |
| --- | --- | --- |
| `XYO_LINT_BUILD_CLI` | `ON` | Build the `xyo-lint` CLI executable. |
| `XYO_LINT_BUILD_TESTS` | `ON` | Build `xyo-lint-tests` and register the `xyo-lint-unit` CTest. |
| `XYO_LINT_NO_EXCEPTIONS` | `ON` | Compile with `-fno-exceptions -fno-rtti` (`/EHs-c- /GR-` on MSVC). |

## Quick example

```cpp
#include "xyo_lint/linter.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) return 1;

    xyo::lint::Program program;
    std::string error;
    if (!xyo::lint::loadProgramFromFile(argv[1], program, &error)) {
        std::cerr << "load failed: " << error << "\n";
        return 1;
    }

    // Lint selected finder groups/names.
    xyo::lint::LintOptions lintOptions;
    lintOptions.detectors = "bugs,smells";
    lintOptions.ignoreLooseBlocks = false;
    xyo::lint::LintResult result =
        xyo::lint::lintProgram(program, lintOptions);

    std::cout << xyo::lint::formatIssuesConsole(program, result);
    // Other formatters:
    //   formatIssuesJson(program, result)
    //   formatIssuesCsv(program, result)

    // Extract selected metrics.
    xyo::lint::MetricOptions metricOptions;
    metricOptions.metrics = "block_count,hat_count,halstead_volume";
    auto metrics = xyo::lint::extractMetrics(program, metricOptions);
    std::cout << xyo::lint::formatMetricsJson(program, metrics);

    // Discovery helpers:
    for (const auto& name : xyo::lint::listFinders("bugs")) { (void)name; }
    for (const auto& name : xyo::lint::listMetrics()) { (void)name; }

    return 0;
}
```

## Analysis API

### `LintOptions`

```cpp
struct LintOptions {
    /// Comma-separated finder names or groups: "all", "default", "bugs", "smells", "perfumes"
    std::string detectors = "all";
    bool ignoreLooseBlocks = false;
};
```

Detector tokens may be comma- or whitespace-separated and are combined as a union. `default` selects bugs + smells; `all` includes perfumes. Unknown finder names are ignored by `lintProgram` (the CLI rejects them).

### `LintResult` and `lintProgram`

```cpp
struct LintResult {
    std::vector<Issue> issues;
    int bugCount = 0;
    int smellCount = 0;
    int perfumeCount = 0;
};

LintResult lintProgram(const Program& program, const LintOptions& options = {});
```

Runs the selected finders in deterministic registration order. The per-type counters reflect the emitted `Issue::type` values.

### `MetricOptions`, `MetricResult`, and `extractMetrics`

```cpp
struct MetricOptions {
    /// Comma-separated metric names or "all"
    std::string metrics = "all";
};

struct MetricResult {
    std::string name;
    double value = 0.0;
};

std::vector<MetricResult> extractMetrics(const Program& program,
                                        const MetricOptions& options = {});
```

Runs selected metric extractors in registration order. Unknown metric names are ignored by the API.

### Discovery

```cpp
std::vector<std::string> listFinders(const std::string& group = "all");
std::vector<std::string> listMetrics();
```

`listFinders(group)` accepts `"all"`, `"bugs"`, `"smells"`, and `"perfumes"`; unknown groups return an empty vector. `listMetrics()` returns all 63 metric names.

## Loading and parsing

All functions are in `xyo_lint/ast.hpp` (included by the umbrella header), return `false` on failure, and fill `errOut` when provided:

```cpp
bool parseProjectJson(const std::string& jsonStr, Program& out,
                      std::string* errOut = nullptr);

bool loadProgramFromFile(const std::string& path, Program& out,
                         std::string* errOut = nullptr);

bool loadProgramFromSb3Bytes(const uint8_t* data, size_t size, Program& out,
                             std::string* errOut = nullptr);
```

- `parseProjectJson` parses a Scratch `project.json` string; it requires a `targets` array.
- `loadProgramFromFile` reads a file, detects ZIP magic (`PK\x03\x04`), and either extracts `project.json` from the `.sb3` archive or parses the bytes as JSON. It sets `Program::name` to the file basename.
- `loadProgramFromSb3Bytes` extracts and parses `project.json` from in-memory `.sb3` ZIP bytes.

Example error messages include `Failed to parse project.json`, `project.json missing targets array`, and `SB3 archive does not contain project.json`.

## Data model

### `Program`

```cpp
struct Program {
    std::string name;
    std::vector<Target> targets;
    std::vector<std::string> extensions;
    std::string semver;

    const Target* stage() const;
    const Target* findTarget(const std::string& targetName) const;
};
```

### `Target`

A stage or sprite. Identity/properties: `name`, `isStage`, `visible`, `x`, `y`, `size`, `direction`, `draggable`, `rotationStyle`, `currentCostume`, `volume`, `layerOrder`. Resources: `variables` (`id -> Variable`), `lists` (`id -> ScratchList`), `broadcasts` (`id -> message name`), `costumes`, `sounds`. Code: `blocks` (`unordered_map` for O(1) lookup), `blockOrder` (insertion order for deterministic traversal), `scripts` (top-level block IDs), `procedures` (`ProcedureInfo`). Lookup helpers: `getBlock(id)`, `findProcedureByProccode`, `findProcedureByDefBlock`.

### `Block`, `Input`, `Field`, `Mutation`

`Block` stores `id`, `opcode`, `next`, `parent`, `topLevel`, `shadow`, `x`/`y`, `inputs` (`std::map<std::string, Input>`), `fields` (`std::map<std::string, Field>`), and an optional `Mutation` (`hasMutation`). `std::map` makes iteration deterministic.

`Input` decodes Scratch input arrays: `shadowType` (`1` shadow, `2` no shadow, `3` obscured shadow), `hasObscuredShadow`, `blockId` for block-pointer inputs, and literal fields (`literalType`, `literalValue`, `literalId`, `isLiteral`). Literal types follow Scratch conventions (numbers `4..8`, color `9`, string `10`, broadcast `11`, variable `12`, list `13`).

`Field` holds `value` and optional `id`. `Mutation` preserves `proccode`, `argumentIds`, `argumentNames`, `argumentDefaults`, `warp`, and `hasNext`.

### `ProcedureInfo`

`defBlockId`, `protoBlockId`, `proccode`, `argIds`, `argNames`, `argDefaults`, `warp`, and `bodyFirstBlockId`.

## Issue model and finder interface

```cpp
enum class IssueType { Bug, Smell, Perfume };
enum class IssueSeverity { Low, Medium, High };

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
    virtual std::string name() const = 0;
    virtual IssueType issueType() const = 0;
    virtual IssueSeverity defaultSeverity() const { return IssueSeverity::Medium; }
    virtual void check(const Program& program, std::vector<Issue>& out,
                       bool ignoreLooseBlocks = false) const = 0;
};
```

`issueTypeToString(IssueType)` returns `"BUG"`, `"SMELL"`, or `"PERFUME"`; `issueSeverityToString(IssueSeverity)` returns `"LOW"`, `"MEDIUM"`, or `"HIGH"`.

- `finderName` is the canonical finder ID.
- `actorName` is the sprite/stage name.
- `scriptId` is the top-level script or procedure block ID when applicable.
- `blockId` is the offending/highlighted block ID when applicable.
- `hint` is the canonical LitterBox hint key (not translated prose).

## Metric interface

```cpp
class MetricExtractor {
public:
    virtual ~MetricExtractor() = default;
    virtual std::string name() const = 0;
    virtual double calculate(const Program& program) const = 0;
};
```

See [Metrics](/lint/metrics/) for all 63 metric names and formulas.

## AST classification and helpers

```cpp
enum class BlockCategory {
    Motion, Looks, Sound, Events, Control, Sensing, Operators,
    Variables, List, MyBlocks, Pen, Music, TextToSpeech, Translate, Other
};

BlockCategory getBlockCategory(const std::string& opcode);
bool isHatBlock(const std::string& opcode);
bool isEventHat(const std::string& opcode);
bool isLoopBlock(const std::string& opcode);
bool isControlBlock(const std::string& opcode);
bool isTerminatingBlock(const std::string& opcode);
bool isReporterBlock(const std::string& opcode);
bool isBooleanBlock(const std::string& opcode);
bool isShadowOpcode(const std::string& opcode);
```

`getBlockCategory` is prefix-based and classifies `data_*list*` opcodes as `List`. Hat/event/loop/terminating/boolean/reporter/shadow predicates cover the Scratch 3.0 opcode sets (including `control_start_as_clone`, `procedures_definition`, list reporters, and argument reporters).

Inspection and evaluation:

```cpp
const Input* getInput(const Block& block, const std::string& inputName);
const Block* getInputBlock(const Target& target, const Block& block,
                           const std::string& inputName);
std::string getFieldValue(const Block& block, const std::string& fieldName);
std::string getFieldId(const Block& block, const std::string& fieldName);

std::optional<double> evalStaticNumber(const Target& target, const Input& input);
std::optional<double> evalStaticNumberBlock(const Target& target, const Block& block);
std::optional<std::string> evalStaticString(const Target& target, const Input& input);
std::optional<bool> evalStaticBool(const Target& target, const Block& block);
```

`evalStaticNumber` handles finite numeric literals and static arithmetic (`+ - * / mod round`), rejecting division/mod by zero and non-finite results. `evalStaticString` handles literal strings and constant `operator_join`. `evalStaticBool` handles `not` (empty `not` is true in Scratch), static `and`/`or`, and comparisons of static numbers or case-insensitive strings.

Traversal and clone comparison:

```cpp
void walkScript(const Target& target, const std::string& startBlockId,
                const std::function<void(const Block&)>& fn);
void walkStatements(const Target& target, const std::string& startBlockId,
                    const std::function<void(const Block&)>& fn);
void walkExpressions(const Target& target, const std::string& blockId,
                     const std::function<void(const Block&)>& fn);
int countScriptStatements(const Target& target, const std::string& startBlockId);

bool scriptsEqual(const Target& a, const std::string& startA,
                  const Target& b, const std::string& startB, int mode = 1);
```

- `walkScript` visits all reachable blocks through inputs, sub-stacks, and `next`, with cycle protection.
- `walkStatements` visits statement chains and `SUBSTACK`/`SUBSTACK2`.
- `walkExpressions` visits expression inputs only.
- `countScriptStatements` counts statements excluding hats and shadow blocks.
- `scriptsEqual` modes: `1` = Type-1 exact equality (literal and field values included); `2` = Type-2 renamed (normalizes literals, ignores fields); `3` = Type-3 near-miss (compares Type-2 forms with similarity `>= 0.85` and length ratio `>= 0.8`).

## Formatters

All six formatters are pure functions returning the formatted document as a `std::string`:

```cpp
std::string formatIssuesConsole(const Program& program, const LintResult& result);
std::string formatIssuesJson(const Program& program, const LintResult& result);
std::string formatIssuesCsv(const Program& program, const LintResult& result);

std::string formatMetricsConsole(const Program& program,
                                 const std::vector<MetricResult>& results);
std::string formatMetricsJson(const Program& program,
                              const std::vector<MetricResult>& results);
std::string formatMetricsCsv(const Program& program,
                             const std::vector<MetricResult>& results);
```

See the [CLI Reference](/lint/cli/) for the exact schemas and output examples. The functions escape JSON strings and apply RFC-4180 CSV quoting when needed. Batch combining (blank-line separated console documents, JSON array wrapping, single CSV header) is implemented in the CLI's `main.cpp`; library callers combine documents themselves.
