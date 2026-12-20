# xyo-lint architecture and LitterBox compatibility guide

`xyo-lint` (`packages/linter`) is a standalone C++20 static analyzer and
metrics extractor for Scratch 3.0 projects (`.sb3` and `project.json`). It is
the native counterpart of [se2p/LitterBox](https://github.com/se2p/LitterBox):
the issue taxonomy, canonical issue-finder IDs, metric IDs, and metric
definitions are aligned with LitterBox, while the implementation uses a small
Scratch-specific AST over the JSON/ZIP helpers in `xyo-mir` instead of
LitterBox's Java AST, parser, and CFG framework.

This document covers the package architecture, AST model, analysis pipeline,
metric formulas, output formats, performance characteristics, benchmark
methodology, and the exact compatibility boundaries with LitterBox. See
[`packages/linter/README.md`](../packages/linter/README.md) for build and CLI
quick-start instructions and the complete finder/metric tables.

## 1. Goals and compatibility contract

| Area | Compatibility target |
| --- | --- |
| Input | Scratch 3.0 `project.json`, raw JSON, `.sb3` ZIP archives containing `project.json`. |
| Issue finders | 47 bug finders, 44 selectable smell finder names plus the shared clone-detection engine (45 smell checks, matching the bug/smell/perfume grouping), 29 perfume finders. Canonical `snake_case` IDs match LitterBox (`endless_recursion`, `comparing_literals`, `used_variables`, ...). |
| Issue types | `BUG`, `SMELL`, `PERFUME` with LitterBox polarity (bugs/smells are problems, perfumes are positive patterns). |
| Severity | `LOW`, `MEDIUM`, `HIGH`; each finder declares a default matching its LitterBox counterpart. |
| Metrics | 63 metric extractors with LitterBox metric keys and definitions (`block_count`, `statement_count`, `halstead_volume`, `ct_score`, `token_entropy`, `slice_coverage`, ...). |
| `ignore_loose_blocks` | Supported as a per-run option and CLI flag; finders that depend on loose blocks honor it. |
| Runtime | No JVM, no LLVM, no Scratch VM, no exceptions or RTTI required. Only the JSON/ZIP utilities from `xyo::mir` are linked. |
| Output | Stable console/JSON/CSV schemas with the same canonical finder/metric IDs. Output containers are xyo-lint's own schemas, not LitterBox's annotated-Scratch output. |

"100% compatible" in this package means **analysis behavior and identifier
compatibility**: the same project should produce the same categories of
findings under the same finder IDs and the same metric numbers as LitterBox's
general (non-robot) finders and metrics. xyo-lint does not implement
LitterBox's LLM, mBlock robot-specific finders, project-download commands,
annotated `.sb3` writer, or Java report templates.

## 2. Package layout

```text
packages/linter/
├── CMakeLists.txt
├── include/xyo_lint/
│   ├── ast.hpp          # Program/Target/Block/Input/Field/Mutation model and helpers
│   ├── issue.hpp        # Issue, IssueType, IssueSeverity, IssueFinder interface
│   ├── metric.hpp       # MetricResult and MetricExtractor interface
│   └── linter.hpp       # LintOptions/LintResult/MetricOptions and public API
├── src/
│   ├── ast.cpp          # JSON/SB3 loading, parsing, traversal, static evaluation
│   ├── linter.cpp       # Registry wiring, detector/metric selection, formatters
│   ├── registry.hpp     # Internal registration function declarations
│   ├── bugs_1..4.cpp    # 47 bug finders
│   ├── smells_1..4.cpp  # 44 registered smell finders (+ shared clone engine)
│   ├── perfumes_1..2.cpp# 29 perfume finders
│   └── metrics_1..3.cpp # 63 metric extractors
├── tools/xyo-lint/main.cpp  # CLI argument parsing, path expansion, batch output
└── tests/test_linter.cpp    # Unit tests for registry, finders, metrics, formats
```

CMake builds one static library (`xyo_lint`, alias `xyo::lint`), optional CLI
(`xyo-lint`), and optional test binary (`xyo-lint-tests`, CTest name
`xyo-lint-unit`). If `xyo::mir` is not already defined as a CMake target, the
standalone build adds `../xyo-mir` with its CLI/tests disabled. The library and
CLI are compiled with `-fno-exceptions -fno-rtti` by default
(`XYO_LINT_NO_EXCEPTIONS=ON`; MSVC uses `/EHs-c- /GR-`).

## 3. AST model

The AST is a lightweight, read-only analysis representation. It preserves every
block field and input needed by LitterBox-style finders and metrics while
discarding assets, comments, monitors, and editor-only layout details beyond
block `x`/`y`.

### 3.1 Program and targets

```cpp
struct Program {
    std::string name;                  // set to input basename by loadProgramFromFile
    std::vector<Target> targets;
    std::vector<std::string> extensions;
    std::string semver;
    const Target* stage() const;
    const Target* findTarget(const std::string& name) const;
};
```

A `Target` corresponds to a Scratch stage or sprite:

- identity and properties: `name`, `isStage`, `visible`, `x`, `y`, `size`,
  `direction`, `draggable`, `rotationStyle`, `currentCostume`, `volume`,
  `layerOrder`;
- project resources scoped to the target:
  - `variables`: `id -> Variable { id, name, initialValue, isCloud }`
  - `lists`: `id -> ScratchList { id, name, initialItems }`
  - `broadcasts`: `id -> message name`
  - `costumes` (`name`, `assetId`, `dataFormat`) and `sounds` (same fields)
- code:
  - `blocks`: `std::unordered_map<std::string, Block>` for O(1) lookup by block ID
  - `blockOrder`: insertion order from `project.json`, used for deterministic
    traversal and metric ordering (important because `blocks` is unordered)
  - `scripts`: top-level block IDs (`topLevel: true`), in project order
  - `procedures`: extracted `ProcedureInfo` for each top-level
    `procedures_definition`
- lookup helpers: `getBlock(id)` and procedure lookups by definition block or
  proccode.

`ProcedureInfo` stores `defBlockId`, `protoBlockId`, `proccode`, `argIds`,
`argNames`, `argDefaults`, `warp`, and `bodyFirstBlockId` (`definition.next`).

### 3.2 Blocks, inputs, fields, mutations

```cpp
struct Block {
    std::string id, opcode, next, parent;
    bool topLevel = false;
    bool shadow = false;
    double x = 0.0, y = 0.0;
    std::map<std::string, Input> inputs;
    std::map<std::string, Field> fields;
    Mutation mutation;
    bool hasMutation = false;
};
```

`std::map` is used for inputs and fields so iteration is deterministic and
finders can reproduce LitterBox visitor order without depending on JSON object
order. `Block::next` is the statement chain link; `parent` is preserved for
structure checks.

#### Inputs

Scratch `project.json` inputs are arrays. `parseInput` decodes:

- `shadowType` (`1` = shadow, `2` = no shadow/block, `3` = obscured shadow) and
  `hasObscuredShadow = (shadowType == 3)`;
- `blockId` when the second element is a block ID string;
- a literal slot when the second element is `[literalType, value, id?]`:
  `literalType`, `literalValue` (scalars stringified; integral doubles without
  a decimal point), optional `literalId` (variable/list/broadcast IDs);
- `isLiteral` distinguishes literal arrays from block-pointer inputs.

Literal types follow Scratch conventions: numbers `4..8`, color `9`, string
`10`, broadcast `11`, variable `12`, list `13`.

#### Fields and mutations

`Field { value, id }` stores a field value and its optional ID (variable/list/
broadcast ID, menu option, etc.). `Mutation` preserves `proccode`,
`argumentIds`, `argumentNames`, `argumentDefaults` (decoded from JSON strings
when needed), `warp` (boolean or `"true"` string), and `hasNext` (boolean or
`"true"` string).

### 3.3 Loading and parsing

`loadProgramFromFile(path, out, errOut)` reads the file, detects ZIP magic
(`PK\x03\x04`) and chooses:

- `.sb3`/ZIP: `loadProgramFromSb3Bytes` opens the archive with
  `xyo::mir::ZipReader`, finds `project.json`, extracts it, and calls
  `parseProjectJson`;
- otherwise: reads the bytes as JSON and calls `parseProjectJson`.

`loadProgramFromFile` sets `Program::name` to the file basename; it does not
decode images/sounds. `loadProgramFromSb3Bytes` accepts in-memory archive
bytes. `parseProjectJson` accepts a JSON string and requires a `targets` array.
On failure, the functions return `false` and fill `errOut` with a short message
(`Failed to parse project.json`, `project.json missing targets array`,
`SB3 archive does not contain project.json`, etc.). There are no exceptions.

Parsed data includes `meta.semver`, `extensions[]`, target fields, variable/list/
broadcast maps, costumes/sounds metadata, block properties, input/field/array
literal encodings, and mutation objects. Procedure metadata is extracted after
all blocks are loaded by scanning `scripts` for `procedures_definition` and
reading the `custom_block` input's `procedures_prototype` mutation.

### 3.4 Opcode classification and static helpers

`ast.hpp` exposes classification helpers used by finders and metrics:

- `getBlockCategory(opcode)` -> `Motion`, `Looks`, `Sound`, `Events`, `Control`,
  `Sensing`, `Operators`, `Variables`, `List`, `MyBlocks`, `Pen`, `Music`,
  `TextToSpeech`, `Translate`, or `Other`. Categories are prefix-based with `data_*list*`
  opcodes classified as `List`.
- `isHatBlock`: event hats, `control_start_as_clone`, `procedures_definition`.
- `isEventHat`: `event_whenflagclicked`, `event_whenkeypressed`,
  `event_whenthisspriteclicked`, `event_whenstageclicked`,
  `event_whenbackdropswitchesto`, `event_whengreaterthan`,
  `event_whenbroadcastreceived`, `videoSensing_whenMotionGreaterThan`.
- `isLoopBlock`: `control_forever`, `control_repeat`, `control_repeat_until`,
  `control_while`, `control_for_each`.
- `isControlBlock`: prefix `control_`.
- `isTerminatingBlock`: `control_stop`, `control_delete_this_clone`.
- `isBooleanBlock` / `isReporterBlock`: Scratch reporter/boolean opcode sets
  including operator, motion/looks/sound/sensing reporters, list reporters, and
  argument reporters.
- `isShadowOpcode`: `*_menu`, `procedures_prototype`, `note`, `math_number`,
  `text`, `colour_picker`.

AST inspection helpers:

- `getInput(block, name)` / `getInputBlock(target, block, name)`;
- `getFieldValue(block, name)` / `getFieldId(block, name)`;
- `evalStaticNumber(input)` / `evalStaticNumberBlock(block)` — finite numeric
  literals and static arithmetic (`+ - * / mod round`), rejecting division/mod
  by zero and non-finite results;
- `evalStaticString(input)` — literal strings and constant `operator_join`;
- `evalStaticBool(block)` — `not` (empty `not` is true in Scratch), `and`/`or`
  with static operands, and comparisons of static numbers or case-insensitive
  strings.

Traversal helpers:

- `walkScript(target, startId, fn)` — all reachable blocks through inputs,
  sub-stacks, and `next`, with cycle protection;
- `walkStatements(target, startId, fn)` — statement chain and `SUBSTACK`/
  `SUBSTACK2`;
- `walkExpressions(target, blockId, fn)` — expression inputs only;
- `countScriptStatements(target, startId)` — statements excluding hats and
  shadow blocks.

Clone equality: `scriptsEqual(a, startA, b, startB, mode)` canonicalizes script
trees to a string.

- **Type 1** (exact): includes literal values and field values.
- **Type 2** (renamed): normalizes literal values to `#<literalType>` and
  ignores fields, so renamed variables/messages/literals match.
- **Type 3** (near-miss): compares the Type-2 forms and accepts a similarity
  threshold of `>= 0.85`, requiring length ratio `>= 0.8` and measuring common
  prefix + suffix over the longer string.

This is the basis of `clone_type_1`, `clone_type_2`, `clone_type_3`,
`duplicated_script`, and related clone/duplication smells.

### 3.5 AST differences from LitterBox

LitterBox builds a richer Java AST with explicit statement/expression/event
classes, AST metadata, raw token positions, and a separate CFG/PDG framework.
xyo-lint stores the Scratch block graph directly and implements LitterBox's
semantics as targeted traversals over `Target::blocks`/`scripts`/fields, with
helper layers for metric-specific models:

- no Java AST node classes, comments, or source annotations;
- no `.sb2`/mBlock project support (only Scratch 3.0 JSON/SB3);
- procedure, menu, and expression semantics are reconstructed from opcodes,
  fields, input structures, and mutations;
- CFG/PDG-based metrics and token entropy build their own graph/token models in
  `metrics_2.cpp`/`metrics_3.cpp`;
- all result values are `double` (`MetricResult`), matching LitterBox's
  `double calculateMetric(...)` API.

## 4. Finder architecture

### 4.1 Interfaces and data

`issue.hpp` defines:

```cpp
enum class IssueType { Bug, Smell, Perfume };
enum class IssueSeverity { Low, Medium, High };

class IssueFinder {
public:
    virtual ~IssueFinder() = default;
    virtual std::string name() const = 0;                   // canonical snake_case
    virtual IssueType issueType() const = 0;
    virtual IssueSeverity defaultSeverity() const { return IssueSeverity::Medium; }
    virtual void check(const Program& program, std::vector<Issue>& out,
                       bool ignoreLooseBlocks = false) const = 0;
};
```

Each finding is an `Issue`:

- `finderName` — canonical finder ID (same as the `name()` of the finder);
- `type` — `BUG`, `SMELL`, or `PERFUME`;
- `severity` — default severity from the finder, or an override for a variant;
- `actorName` — sprite/stage name;
- `scriptId` — top-level script or procedure block ID when applicable;
- `blockId` — offending/highlighted block ID when applicable;
- `hint` — LitterBox hint key. Many issues use the finder name; variant sites
  use LitterBox variant keys such as `blocking_if_else_inside_loop`,
  `endless_recursion_procedure`, `endless_recursion_broadcast`,
  `busy_waiting_all`/`_clone`/`_script`, `unused_variables_list`,
  `middle_man_broadcast`/`_procedure`, `loop_zero`/`loop_one`,
  `empty_parameter_direction`/`_color`/`_position`,
  `multiple_attribute_modifications_custom`/`_saythink`,
  `unnecessary_if_after_until_else`, and timed-statement variants such as
  `unnecessary_wait`/`_glide`/`_glide_xy`/`_think`/`_say`.

Hints in xyo-lint are canonical keys, not translated prose. LitterBox's
translation files (`IssueNames_en.properties`, `IssueHints_en.properties`) use
those keys for localized display names/hints; consumers can join on the same
keys if they need prose.

### 4.2 Registration and selection

`registry.hpp` declares registration functions:

- `registerBugsPart1..4` — 12 + 12 + 12 + 11 = 47 bug finders;
- `registerSmellsPart1..4` — 11 + 11 + 11 + 11 = 44 registered smell finders
  (`ClonedCodeFinder` contributes `clone_type_1/2/3`; the shared clone engine
  corresponds to the separate `cloned_code` implementation unit counted in
  LitterBox's smell package);
- `registerPerfumesPart1..2` — 15 + 14 = 29 perfume finders;
- `registerMetricsPart1..3` — 20 + 18 + 25 = 63 metric extractors.

`linter.cpp` builds the finder/metric tables once in function-local statics and
iterates in registration order so `LintResult` and metric output are
deterministic. `listFinders(group)` filters by group (`all`, `bugs`, `smells`,
`perfumes`; unknown returns empty); `listMetrics()` returns all metric names.

Detector tokens are parsed from comma/whitespace-separated lists
(`splitCsv`). Tokens can be:

- `all` — all finder types (default for `LintOptions::detectors` and CLI);
- `default` — bugs + smells (not perfumes);
- `bugs`, `smells`, `perfumes` — category groups;
- exact finder names — selected individually.

Multiple group/name tokens combine as a union: a finder runs if it is selected
by any group or name. Finder-level counters (`bugCount`, `smellCount`,
`perfumeCount`) count returned issues by `Issue::type`, not by finder invoked.
Unknown finder names are ignored by `lintProgram` (so an invalid name yields
no issues); the CLI validates against `listFinders("all")` and exits 1.

Metric selection is the same CSV model: `all` (default) runs every extractor;
otherwise only exact names run. Unknown names are ignored by `extractMetrics`
(and rejected by the CLI's `--metrics` validation).

`ignoreLooseBlocks` is passed to every finder. Finders that analyze scripts
skip roots without event/hat/procedure context (loose blocks) when true; some
finders explicitly treat loose blocks as the subject (e.g. `dead_code`,
`no_working_scripts`) and either remain active or no-op as appropriate to
LitterBox behavior.

### 4.3 Finder categories and catalog

The classifier and finder implementations cover LitterBox's three categories:

- **Bugs** — code that is likely wrong or cannot behave as intended: missing
  resources/asks/clones/pen state, invalid actor blocks, type errors, constant
  comparisons, infinite loops/recursion, dead clones, unreachable code,
  mismatched message names, misplaced parameters/literals, etc.
- **Smells** — code that runs but is hard to maintain or understand: duplicated
  code (three clone types), duplicated scripts/sprites, dead/loose code, empty
  bodies/scripts/sprites/projects, long scripts, deep nesting, unused
  variables/parameters/procedures/answers, redundant operations, zero-time
  actions, naming problems, busy waiting, sequential repetition, multiple
  overwrites, etc.
- **Perfumes** — positive patterns that demonstrate good Scratch practices:
  proper ask/answer interaction, valid termination, loops around sensing,
  parallelization, broadcast correctness/coordination, list/custom-block use,
  initialization of looks/position/variables, mouse/object following, gliding,
  movement in loops, useful floating-point range checks, timers, etc.

The complete one-line description of every finder is in
[`packages/linter/README.md`](../packages/linter/README.md). For reference, the
canonical names are:

**Bugs (47):** `ambiguous_custom_block_signature`,
`ambiguous_parameter_name_used`, `blocking_if_else`,
`call_without_definition`, `comparing_literals`,
`custom_block_with_forever`, `custom_block_with_termination`,
`endless_recursion`, `expression_as_touching_or_color`,
`floating_point_comparison`, `forever_inside_if`, `forever_inside_loop`,
`hide_without_show`, `illegal_parameter_refactor`,
`immediate_delete_clone_after_broadcast`,
`immediate_stop_after_say_think`, `inappropriate_handler_delete_clone`,
`interrupted_loop_sensing`, `invalid_actor_blocks`, `invalid_number_string`,
`key_set_position`, `message_as_literal`, `message_never_received`,
`message_never_sent`, `missing_ask`, `missing_backdrop_switch`,
`missing_clone_call`, `missing_clone_initialization`, `missing_erase_all`,
`missing_initialization`, `missing_loop_mouse_position`,
`missing_loop_sensing`, `missing_pen_down`, `missing_pen_up`,
`missing_resource`, `missing_termination`, `missing_wait_until_condition`,
`no_working_scripts`, `orphaned_parameter`, `overwritten_visual_effect`,
`parameter_as_literal`, `parameter_out_of_scope`, `recursive_cloning`,
`redundant_assignment`, `terminated_loop`, `type_error`, `variable_as_literal`.

**Smells (44 registered finder names + shared `cloned_code` engine):**
`ambiguous_parameter_name_unused`, `busy_waiting`, `clone_type_1`,
`clone_type_2`, `clone_type_3`, `dead_code`, `delete_clone_in_loop`,
`double_if`, `duplicate_sprite`, `duplicated_script`,
`duplicated_scripts_covering`, `empty_control_body`, `empty_custom_block`,
`empty_parameter`, `empty_project`, `empty_script`, `empty_sprite`,
`inappropriate_intimacy`, `long_script`, `message_naming`, `middle_man`,
`multiple_attribute_modifications`, `nested_loops`, `pointless_timer_reset`,
`same_variable_different_sprite`, `sequential_actions`, `sprite_naming`,
`stuttering_movement`, `unnecessary_boolean`, `unnecessary_if`,
`unnecessary_if_after_until`, `unnecessary_loop`, `unnecessary_message`,
`unnecessary_move`, `unnecessary_rotation`, `unnecessary_size_change`,
`unnecessary_stop_script`, `unnecessary_time`, `unused_answer`,
`unused_custom_block`, `unused_parameter`, `unused_variables`, `useless_wait`,
`variable_initialization_race`.

**Perfumes (29):** `ask_and_answer_perfume`, `backdrop_switch`,
`boolean_expression`, `collision`, `conditional_inside_loop`,
`controlled_broadcast_or_stop`, `coordination`, `correct_broadcast`,
`custom_block_usage`, `directed_motion`, `gliding_motion`,
`initialisation_of_looks`, `initialisation_of_position`, `list_usage`,
`loop_sensing`, `matching_parameter`, `mouse_follower`, `movement_in_loop`,
`nested_conditional_checks`, `nested_loops_perfume`, `object_follower`,
`parallelisation`, `responsive_loop_sensing`, `say_sound_synchronisation`,
`timer`, `used_variables`, `useful_position_check`, `valid_termination`,
`waiting_check_stop`.

## 5. Metric architecture and formulas

### 5.1 Model and conventions

```cpp
struct MetricResult { std::string name; double value = 0.0; };

class MetricExtractor {
public:
    virtual ~MetricExtractor() = default;
    virtual std::string name() const = 0;
    virtual double calculate(const Program& program) const = 0;
};
```

Metrics are pure functions of `Program` and are computed independently in
registration order (parts 1–3). Several helpers are shared across extractors
inside a file:

- `metrics_1.cpp`: LitterBox-compatible block/statement/category statistics,
  CT (computational thinking) scores, `ScratchBlocks`-style renderer for line
  widths, and variable-name helpers.
- `metrics_2.cpp`: Halstead analyzer, statement/nesting/stacked counters, a
  `ScratchCfg` builder (procedures, calls, broadcasts, clones, events, timed
  nodes), interprocedural CFG/PDG slice coverage, and the ScratchBlocks line
  renderer for maximum line width.
- `metrics_3.cpp`: category/opcode counters, variables/list use counters,
  LitterBox-compatible tokenizer, CFG/PDG/slice-profile analyzer, and the
  remaining category/compound metrics.

Across metrics, strings use Java/UTF-16 length semantics (`utf16Length` /
`javaStringLength`) to match LitterBox's `String.length()`. Blocks are deduped
with visited sets and recursion guards; shadow/menu blocks are excluded from
normal block counts except where LitterBox's visitors explicitly count a
wrapper or literal. Empty denominators return `0` rather than `NaN`.

### 5.2 Counting and size metrics

| Metric | Formula |
| --- | --- |
| `block_count` | `Σ blocks` over script/procedure units using LitterBox `BlockCount` semantics: counts statement/expression/event/procedure-header AST nodes and synthetic menu/position wrappers that LitterBox's visitor counts, excludes metadata and shadow-less literal containers according to `BlockCount` overrides. |
| `statement_count` | Count of statement/event/procedure nodes reachable in scripts and procedures (`ProcedureDefinition`, event hats, `Stmt`s); loose-only expression scripts are not counted. |
| `avg_block_statement_count` | `block_count / statement_count` if `statement_count > 0`, else `0`. |
| `sprite_count` | Number of targets with `isStage == false`. |
| `costume_count` | Sum of costume counts over non-stage sprites. |
| `backdrop_count` | Number of costumes on the stage target. |
| `script_count` | Number of top-level non-procedure scripts, excluding loose reporter-only scripts. |
| `procedure_count` | Number of `procedures_definition` blocks. |
| `hat_count` | Number of event hat blocks in top-level scripts, excluding procedure definitions. |
| `length_longest_script` | `max` over top-level scripts/procedures of (1 for hat/definition + count of statements in its chain). |
| `most_complex_script` | `max` over scripts/procedures of `1 +` count of complex control opcodes (`control_if`, `control_if_else`, `control_wait_until`, `control_repeat_until`, `control_forever`, `control_repeat`). |
| `max_block_statement_count` | Maximum block count of one statement or event chain unit, approximated by `blockCountBlock` over the condition/expression body plus wrappers (LitterBox `MaxBlockStatementCount`). |
| `max_nested_block_count` | Maximum nesting depth of nesting control opcodes (`if`, `if_else`, `repeat`, `forever`, `repeat_until`) across scripts/procedures; each control body increments depth. |
| `max_stacked_statement_count` | Maximum length of consecutively "stacked" side-effecting statements before a reset opcode/branch, using LitterBox's reset/increment Opcode sets and expression-field bump rules. |
| `avg_line_width_count` | Mean over rendered ScratchBlocks source lines of `utf16Length(line)`, rounded to 2 decimals (HALF_UP). |
| `max_line_width_count` | Maximum `utf16Length(line)` over rendered ScratchBlocks source lines. |
| `token_entropy` | `H = -Σ p_i log2(p_i)` over the multiset of AST tokens emitted by the LitterBox-compatible tokenizer. |

### 5.3 Category and coupling metrics

Program units are scripts and procedures. Category counts use LitterBox's
block categories (events, sound, motion, looks, control, sensing,
variables/data, operators); `looks_*` blocks inside looks-blocked contexts and
similar visitor overrides are respected by the shared traversal.

| Metric | Formula |
| --- | --- |
| `control_block_count` | Total count of control-category blocks. |
| `events_block_count` | Total count of events-category blocks. |
| `motion_block_count` | Count of `motion_*` blocks. |
| `looks_block_count` | Count of `looks_*` blocks. |
| `sound_block_count` | Count of `sound_*` blocks. |
| `sensing_block_count` | Count of `sensing_*` blocks. |
| `operators_block_count` | Count of `operator_*` blocks. |
| `variables_block_count` | Count of variable/list blocks and identifiers with LitterBox `VariablesBlockCount` visitor rules (direct variable statements and list blocks, nested list index/value operands, etc.). |
| `variables_block_count_only_direct_variable` | Count of direct variable use sites (variable literal slots) excluding nested list/index/statement wrapper double-counting. |
| `list_block_count_only_direct_list` | Count of direct list blocks/list literal uses under LitterBox `ListUseCount` rules. |
| `boolean_operation_count` | Count of `operator_and`, `operator_or`, `operator_not`. |
| `literal_count` | Count of numeric/string/key/menu literal nodes using LitterBox `LiteralCount` rules (color literals and variable/list references are not counted; menu literal values may be). |
| `pen_block_count` | Count of `pen_*` blocks. |
| `music_block_count` | Count of `music_*` blocks. |
| `text_to_speech_block_count` | Count of `text2speech_*` blocks. |
| `translate_block_count` | Count of `translate_*` blocks. |
| `my_blocks_block_count` | Count of `procedures_definition`, `procedures_call`, and argument reporter blocks. |
| `undefined_block_count` | Count of reachable non-shadow blocks whose opcode is absent from the known Scratch/extension opcode table. |
| `say_hello_block_count` | Count of `looks_say` blocks with a literal `"Hello!"` message. |
| `using_pen` | `min(1, pen_block_count)`. |
| `category_entropy` | For each unit `u`, `H_u = -Σ_{c=1..8} p_c log2(p_c)` where `p_c = category_count_c / unit_block_count`; result = `Σ_u H_u` (negated entropy accumulated, reported positive). |
| `cohesion` | For each unit, `distinct_categories / unit_block_count`; result = sum over units. |

### 5.4 Halstead metrics

The Halstead analyzer traverses scripts, procedures, events, statements, and
expressions, collecting operator and operand occurrences (with LitterBox's
normalization of literals, variables, menus, keys, costumes, sounds,
broadcasts, and procedure codes). Let `n1` = unique operators, `n2` = unique
operands, `N1` = total operators, `N2` = total operands.

| Metric | Formula |
| --- | --- |
| `halstead_length` | `N = N1 + N2` |
| `halstead_size` | `n = n1 + n2` (Halstead vocabulary; name is LitterBox's `halstead_size`) |
| `halstead_volume` | `V = N * log2(n)`; `0` if `n = 0` |
| `halstead_difficulty` | `D = (n1 / 2) * (N2 / n2)`; `0` if `n2 = 0` |
| `halstead_effort` | `E = V * D` |

### 5.5 Computational-thinking (Dr. Scratch-style) metrics

Each dimension is an integer score `0..3` (unless summed/averaged) computed by
the rules below:

| Metric | Formula / scoring |
| --- | --- |
| `ct_score_abstraction` | max of: 1 if more than one actor has scripts; 2 if any procedure definition exists; 3 if a clone-start script exists (a clone score takes precedence). |
| `ct_score_data_representation` | max of: 1 for motion/looks basic blocks (movement, looks, costumes/backdrops, say/think, effects, pen group per LitterBox list); 2 for variable modification/show/hide blocks (`set`/`change`/`show`/`hide variable`); 3 for list operations (`add`, `delete`, `insert`, `replace`, `length`, `item`, `contains`, show/hide list). |
| `ct_score_flow_control` | max of: 1 for multi-statement scripts/sub-stacks; 2 for `repeat`/`forever`; 3 for `repeat_until`; also checks nestable control with non-empty body for score 1. |
| `ct_score_logic` | max of: 1 for `if`; 2 for `if_else`; 3 for `and`/`or`/`not` (operators stop recursion so nested logic does not inflate other checks). |
| `ct_score_parallelization` | max over duplicate event keys: green flag duplicates -> 1; same key or sprite/stage click duplicates -> 2; same received message, backdrop, attribute-above-value, or third+ same event -> 3. |
| `ct_score_synchronization` | max of: 1 for `wait`; 2 for `broadcast`, receive, `stop`; 3 for `wait_until`, `broadcast_and_wait`, backdrop-switch event. |
| `ct_score_user_interactivity` | max of: 1 for green flag; 2 for key press, sprite/stage click, mouse down/position, `ask and wait`, `answer`, or mouse-targeted goto/glide/point/touching/distance-to; 3 for loudness event. |
| `ct_score` | sum of the seven dimension scores above. |
| `ct_score_average` | `ct_score / 7.0`. |

### 5.6 Complexity, slice, and graph metrics

`metrics_2.cpp` and `metrics_3.cpp` build a program CFG with entry/exit,
procedure/call-return edges, message receivers, clone handlers, and event
roots, then derive control/data/time dependences and slices.

| Metric | Formula / definition |
| --- | --- |
| `interprocedural_cyclomatic_complexity` | `E - V + 2` on the interprocedural CFG (procedure calls, clone/broadcast/event edges included) plus count of logical `and`/`or` operators. |
| `interprocedural_slice_coverage` | Build per-script CFG and PDG; group statements by defineable; for each defineable compute backward/forward slice iterations (last reference backward slice union earliest definition forward slice) and coverage `slice_size / method_length`; average over defineables, summing repeated keys per script. |
| `slice_coverage` | From `SliceAnalyzer`: for each defineable slice, `|slice| / script_length`; average over all defineable slices (`0` if none/empty). |
| `slice_overlap` | Pairwise slice intersection length divided by each slice size, averaged over defineables (`0` if none). |
| `slice_tightness` | `|intersection of all defineable slices| / script_length` (`0` if script empty). |

`SliceAnalyzer` models CFG nodes for statements, events, attributes, messages,
clones, procedure calls/returns, and build PDG edges from control dependence
(immediate postdominators), data dependence (reaching definitions), and time
dependence (delay propagation from timed nodes). Backward/forward slices follow
PDG predecessors/successors over statement nodes.

### 5.7 Variable-related metrics

| Metric | Formula / definition |
| --- | --- |
| `avg_variable_length_count` | Mean `utf16Length(name)` over the set of distinct variable/list names referenced (fields `VARIABLE`/`LIST`, variable/list literals, variable/list reporters, and non-fixed `sensing_of` properties); `0` if empty. |
| `max_variable_length_count` | Maximum `utf16Length(name)` over the same distinct name set. |
| `variable_count` | Count of distinct variable and list identifiers referenced or declared in reachable script/procedure blocks. |

## 6. CLI and output implementation

`tools/xyo-lint/main.cpp` parses arguments into a small `CliOptions` struct,
supports `check` (default), `stats`/`metrics`, and `list`, validates names
against `listFinders`/`listMetrics`, collects files recursively for `.sb3` and
`.json` extensions (case-insensitive, sorted, canonical-path de-duplicated),
loads each program once, runs analysis, formats a document per input, and
combines documents for batch output.

### 6.1 Files and errors

- Missing/unreadable paths or malformed projects write `xyo-lint: <message>` to
  stderr and set exit code `1`; other inputs continue.
- If no project files are discovered, it reports `no .sb3 or .json files found`
  and returns `1` if an error occurred, otherwise `0`.
- `-o <file>` writes in binary/truncate mode; `-o -` or omitted writes stdout.
- Help/version exit `0`.
- Issue findings themselves do not change the exit code (`check` returns `0`
  when analysis succeeds).

### 6.2 Formatters

The six public formatters are pure functions in `linter.cpp`:

- **Issues console**:
  `Project: <name>` (or `<unnamed>`), then
  `Issues: <total> (bugs=<b>, smells=<s>, perfumes=<p>)`, then one line per
  issue: `  [<TYPE>] <finder> (<sprite>[:<blockId>]) - <hint>`.
- **Issues JSON**: `project`, `summary {total,bugs,smells,perfumes}`, `issues[]`
  with `finder`, `type`, `severity`, `sprite`, `script`, `block`, `hint`.
  Strings use JSON escaping for quotes, backslashes, and control characters.
- **Issues CSV**: header `project,finder,type,severity,sprite,script,block,hint`;
  RFC-4180-style quoting when a field contains comma/quote/newline, with `""`
  quote escaping.
- **Metrics console**: `Project: <name>` then `  <name>: <value>` with 6-digit
  significant precision.
- **Metrics JSON**: `project` and `metrics` object mapping metric names to
  values with 10-digit precision.
- **Metrics CSV**: `project,<metric...>` header and one data row.

Batch combination in `main.cpp`: for one file, the formatter output is written
directly; for multiple files, console documents are separated by a blank line,
CSV keeps only the first header line and appends subsequent data rows, and JSON
documents are wrapped into a top-level array with indentation.

## 7. Performance design

- **Native static analysis only**: no JVM startup, no LLVM/VM, no asset
  extraction. A `.sb3` load reads the ZIP directory, extracts only
  `project.json`, and parses SCALAR values into compact structures.
- **Deterministic, direct AST**: blocks are stored in `std::unordered_map` for
  O(1) ID resolution while `std::map` inputs/fields, `blockOrder`, and script
  vectors provide stable traversal order; `xyo::mir` supplies a small
  allocation-light JSON/ZIP layer instead of heavyweight dependencies.
- **Cycle-safe linear traversals**: finder/metric walkers use per-traversal
  visited sets or explicit chain loops so malformed cyclic scripts cannot loop
  forever; most checks are single passes over reachable blocks, with shared
  precomputation for expensive operations (CFG/PDG/slice builders, ScratchBlocks
  line renderer, tokenizer) inside their own extractors.
- **Allocation and type discipline**: `-fno-exceptions -fno-rtti`, no exception
  unwinding on parse/load errors, `std::optional` for static evaluators,
  `std::string`/`std::vector` structures built once per project and reused by
  all selected finders/metrics. Finders receive `const Program&` and avoid
  mutating AST state.
- **Single load for check/stats**: the CLI parses each input once and runs all
  selected detectors or metrics against that `Program`. When all 63 metrics are
  requested, extractors run independently (for LitterBox parity); the benchmark
  includes the resulting total analysis cost rather than a cached hybrid.
- **No runtime reflection/translation tables**: canonical IDs are compile-time
  literals; hints are plain keys; output formatting is direct string streaming
  into `std::ostringstream`.

These choices are why the benchmark compares `xyo-lint` as a single native
process against a fresh JVM + LitterBox invocation; the comparison deliberately
includes process startup and full I/O for both.

## 8. Benchmark methodology

`benchmarks/lint/run.mjs` is a dependency-free Node.js benchmark (ES modules)
using the shared benchmark helpers `../_shared/repos.mjs` and
`../_shared/stats.mjs`.

### 8.1 Setup and fixtures

1. Locate `xyo-lint`: `--xyo-bin` / `--xyo-lint-bin`, `XYO_LINT_BIN`, or
   default paths (`packages/linter/build/xyo-lint`, `.../Release/xyo-lint`,
   Windows `.exe` variants). The script instructs you to build first if the
   binary is missing.
2. Ensure the LitterBox repository: `benchmarks/.repos/LitterBox` is used if
   present (for fixture discovery and optional jar discovery); with
   `--update-repos` it is cloned (`https://github.com/se2p/LitterBox.git`) or
   fast-forward updated.
3. Synthetic workloads under `benchmarks/.work/lint/`: deterministic projects
   with 50 (`small`), 500 (`medium`), and 5000 (`large`) blocks are generated
   with a fixed `mulberry32` PRNG seed. Scripts contain Scratch 3.0 hats
   (green flag, key pressed, broadcast received, clone start), body templates
   (motion, looks, sound, variable, control, broadcast), occasional loose
   top-level blocks, stage/Sprite1 metadata, and a valid `project.json` written
   both as `.json` and as a single-entry deflated `.sb3` ZIP (custom minimal
   ZIP writer in the script). The `.sb3` path is benchmarked.
4. Real fixtures: if `benchmarks/.repos/LitterBox/<src/test/resources/fixtures
   or src/test/fixtures>` exists, each top-level parseable `.json` project file
   is copied to `benchmarks/.work/lint/real-fixtures/` and benchmarked as a
   single directory input (`xyo-lint` recursively processes the directory;
   LitterBox receives the directory path). Invalid/malformed fixtures are
   skipped and counted.

### 8.2 Timing protocol

For each workload and each command:

- **xyo-lint**:
  - `xyo-lint check --detectors all <path>`
  - `xyo-lint stats --metrics all <path>`
- A **cold** time is measured from the first timed process invocation (spawn +
  file/ZIP I/O + parse + all checks/metrics + stdout write, discarded via
  `stdio: "ignore"`).
- One **warmup** invocation is run and discarded.
- `--runs N` (default 7) timed warm invocations are collected; `summarize`
  computes median and P95 (also min/max/mean in the JSON report).
- Derived statistics: `opsPerSec = 1000 / medianMs`,
  `blocksPerSec = blockCount * 1000 / medianMs`.

Optional LitterBox comparison uses the same `benchInvocation` protocol on a
fresh JVM per invocation:
`java -jar <Litterbox.full.jar> check --path <path> --detectors all` and
`java -jar <Litterbox.full.jar> stats --path <path>`. JVM startup is therefore
part of LitterBox's measured time. Speedup in the report is
`LitterBox median / xyo-lint median` (values > 1 mean xyo-lint is faster).
Jar discovery prefers `*.full.jar` in the LitterBox repo root/target unless
`--litterbox-jar`/`LITTERBOX_JAR` is given; `--build-litterbox` runs
`mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package` when Java and
Maven are detected; `--no-litterbox` skips the comparison.

### 8.3 Outputs

The benchmark writes:

- `benchmarks/lint/results.json`: environment (timestamp, OS, CPU/cores, Node,
  xyo-lint version/binary), LitterBox repo metadata/jar/Java/Maven availability
  and failure reasons, workload metadata (blocks, scripts, targets, file counts,
  JSON/SB3 byte sizes), per-command cold/median/P95 samples, and LitterBox
  comparison results including invocation errors.
- `benchmarks/lint/results.md`: Markdown tables for fixtures, standalone
  latency/throughput, and upstream comparison (or the exact reason comparison
  was skipped and how to enable it), plus notes on what each timing includes.

`--out-dir <dir>` redirects both files. The script performs no network access
unless `--update-repos` is passed and the LitterBox repo is absent; it does not
modify fixtures outside `benchmarks/.work/lint/` and the output directory.

## 9. LitterBox compatibility details and known boundaries

1. **Canonical IDs** — both finder and metric names are copied from LitterBox's
   `NAME` constants (e.g. `unnecessary_time`, `known` hint keys, `halstead_size`,
   `ct_score_*`, `slice_*`). Some JSON fields are renamed for xyo-lint's schema
   (`finder` vs LitterBox report fields) but carry the same values.
2. **Category/name mapping** — `ask_and_answer_perfume` keeps LitterBox's
   perfume ID; `used_variables` is the perfume while `unused_variables` is the
   smell. The variable/list hint split (`unused_variables_list`) is preserved in
   `Issue::hint`.
3. **Bug/smell/perfume polarity** — perfumes are emitted as `PERFUME` issues
   with positive semantics; they are included by `all` and `perfumes`, not by
   `default` (bugs+smells) despite being findings. `default` in xyo-lint means
   bugs+smells; `all` includes perfumes.
4. **Severity** — default severities follow LitterBox's low/medium/high intent;
   some variant findings override severity/hint while sharing the finder ID.
5. **Loose blocks** — `--ignore-loose-blocks` maps to LitterBox's
   `ignoreLooseBlocks`; checks that reason about script roots skip loose roots
   when enabled, while loose-block-specific finders behave consistently.
6. **Metrics** — formulas follow LitterBox's `metrics` package including Java
   string-length semantics, AST-node counting overrides, and CT scoring tables.
   `slice_coverage`/`slice_overlap`/`slice_tightness` and
   `interprocedural_slice_coverage` use a reconstructed CFG/PDG/slice profile
   because LitterBox's Java graph classes are not present; they implement the
   same definitions over the Scratch block graph. `token_entropy` uses a
   reimplementation of LitterBox's token kinds/keys rather than a Java AST.
7. **Unsupported LitterBox surfaces** — mBlock/Codey robot-specific bugs,
   smells, perfumes, metrics, and questions; LLM-assisted analysis; project
   download/mining; annotated Scratch JSON/SB3 output; Graphviz dot output;
   localized hint prose. These are intentionally outside xyo-lint's scope.
8. **Input differences** — Scratch 3.0 `.sb3`/JSON only; no `.sb2` or mBlock
   `.mblock` loading. Unknown/extension opcodes are preserved verbatim, and
   `undefined_block_count`/`invalid_actor_blocks`/`type_error` reason from the
   opcode tables in the port rather than rejecting the project.

For finder-by-finder descriptions and metric one-liners, use
[`packages/linter/README.md`](../packages/linter/README.md); the code in
`packages/linter/src/` is the authoritative implementation of the compatibility
rules above.
