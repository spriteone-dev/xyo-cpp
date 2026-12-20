# xyo-lint (`packages/linter`)

`xyo-lint` is a C++20 static analyzer and metrics extractor for Scratch 3.0
`.sb3` archives and `project.json` files. It is a native, dependency-light port
of the Scratch linter [se2p/LitterBox](https://github.com/se2p/LitterBox): the
finder IDs, bug/smell/perfume taxonomy, severity model, metric keys, and
metric semantics follow LitterBox's canonical analysis, without a JVM or a
Scratch VM runtime.

- **47 bug finders, 45 smell checks, 29 perfume finders** — outright errors and
  risky patterns, maintainability/readability problems, and positive program
  structure respectively.
- **63 metric extractors** — program, category, Halstead, computational
  thinking, complexity, slice, token-entropy, line-width, and variable metrics.
- **Standalone static library** — target `xyo::lint` (`xyo_lint`). Only the JSON
  and ZIP readers from `xyo::mir` are used; there is no LLVM, VM, or renderer
  dependency.
- **Fast native execution** — a small hand-written JSON/ZIP loader, deterministic
  AST, `-fno-exceptions -fno-rtti` build option, and direct block lookups make a
  full lint run a fraction of the cost of starting a JVM and LitterBox.
- **LitterBox-compatible IDs** — canonical `snake_case` finder names
  (`endless_recursion`, `comparing_literals`, `used_variables`, ...) and metric
  names (`block_count`, `halstead_volume`, `ct_score`, ...).
- **Three output formats** — human-readable console text, JSON, and CSV, with
  file output and batch processing of files or directories.

## Build

Requirements: CMake 3.24+, a C++20 compiler (GCC, Clang, or MSVC), and Ninja
(optional). The package has no runtime dependencies outside `packages/xyo-mir`;
when built standalone it adds `../xyo-mir` automatically.

```sh
cmake -S packages/linter -B packages/linter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build packages/linter/build -j
ctest --test-dir packages/linter/build --output-on-failure
```

Build options:

| Option | Default | Effect |
| --- | --- | --- |
| `XYO_LINT_BUILD_CLI` | `ON` | Build the `xyo-lint` command-line executable. |
| `XYO_LINT_BUILD_TESTS` | `ON` | Build `xyo-lint-tests` and register the `xyo-lint-unit` CTest. |
| `XYO_LINT_NO_EXCEPTIONS` | `ON` | Compile with `-fno-exceptions -fno-rtti` (`/EHs-c- /GR-` on MSVC). |

Outputs (for the default build directory):

- `packages/linter/build/xyo-lint` — CLI binary
- `packages/linter/build/xyo-lint-tests` — unit test executable
- `packages/linter/build/libxyo_lint.a` (or platform equivalent) — static library

The standalone build sets `XYO_MIR_BUILD_CLI=OFF` and `XYO_MIR_BUILD_TESTS=OFF`
for its internal `xyo-mir` sub-build.

## CLI usage

```text
xyo-lint [options] <path...>              Check projects (same as 'check')
xyo-lint check [options] <path...>        Find bugs, smells, and perfumes
xyo-lint stats [options] <path...>        Extract project metrics
xyo-lint metrics [options] <path...>      Alias for 'stats'
xyo-lint list [group]                     List available finders or metrics
xyo-lint -h | --help                      Show help
xyo-lint -v | --version                   Show version
```

Input paths may be `.sb3` files, raw `project.json` files, or directories.
Directories are searched recursively for `.sb3` and `.json` files in sorted
order; duplicate paths are de-duplicated. Multiple input paths can be given.

| Option | Description |
| --- | --- |
| `-d`, `--detectors <list>` | Finders to run. Accepts `all` (default), `default` (bugs + smells), `bugs`, `smells`, `perfumes`, or a comma-separated list of finder names. |
| `-m`, `--metrics <list>` | Metrics to extract for `stats`/`metrics`. Accepts `all` (default) or a comma-separated list of metric names. |
| `-f`, `--format <format>` | Output format: `console` (default), `json`, or `csv`. |
| `-o`, `--output <file>` | Write output to `<file>`; default is stdout (`-` also means stdout). |
| `--ignore-loose-blocks` | Ignore loose/unattached blocks during analysis. |
| `-h`, `--help` | Print usage and exit 0. |
| `-v`, `--version` | Print `xyo-lint 0.1.0` and exit 0. |

Both `--option value` and `--option=value` forms are accepted; short options
also accept attached values (`-dall`, `-fjson`). `--` ends option parsing.
Detector/metric names are trimmed and may be comma/whitespace separated. Unknown
finder or metric names are rejected by the CLI (exit status 1); the C++ API
ignores unknown names and returns only matches.

Examples:

```sh
# Lint a single project (all finders, console output)
./packages/linter/build/xyo-lint check project.sb3

# Implicit check command; only bugs and smells, JSON output to a file
./packages/linter/build/xyo-lint --detectors bugs,smells --format json -o report.json project.sb3

# Run selected finders on every project under a directory, CSV output
./packages/linter/build/xyo-lint check -d endless_recursion,message_never_sent -f csv projects/

# Ignore loose blocks and include perfumes
./packages/linter/build/xyo-lint check -d "bugs,smells,perfumes" --ignore-loose-blocks project.sb3

# Extract all metrics as CSV
./packages/linter/build/xyo-lint stats --metrics all --format csv project.sb3

# Extract selected metrics
./packages/linter/build/xyo-lint metrics -m block_count,statement_count,halstead_volume project.sb3

# Discover names
./packages/linter/build/xyo-lint list all
./packages/linter/build/xyo-lint list bugs
./packages/linter/build/xyo-lint list smells
./packages/linter/build/xyo-lint list perfumes
./packages/linter/build/xyo-lint list metrics
```

`check` exits 0 even when issues are found; it returns 1 for CLI errors,
unreadable paths, or malformed projects (remaining inputs are still processed).
`list` with no group is equivalent to `list all`.

### Output formats

**Console — issues**

```text
Project: project.sb3
Issues: 2 (bugs=1, smells=1, perfumes=0)
  [BUG] comparing_literals (Sprite1:abc123) - comparing_literals
  [SMELL] unused_variables (Sprite1) - unused_variables
```

**JSON — issues**

```json
{
  "project": "project.sb3",
  "summary": {"total": 1, "bugs": 1, "smells": 0, "perfumes": 0},
  "issues": [
    {"finder": "comparing_literals", "type": "BUG", "severity": "MEDIUM",
     "sprite": "Sprite1", "script": "hat_id", "block": "abc123", "hint": "comparing_literals"}
  ]
}
```

**CSV — issues**

Header: `project,finder,type,severity,sprite,script,block,hint`.

**Console — metrics**

```text
Project: project.sb3
  block_count: 42
  hat_count: 3
```

**JSON — metrics**

```json
{
  "project": "project.sb3",
  "metrics": {
    "block_count": 42,
    "hat_count": 3
  }
}
```

**CSV — metrics**

Header `project,<selected metric names...>`, followed by one row with the
project name and values.

When multiple inputs are processed in one invocation, console documents are
separated by a blank line, JSON documents are wrapped in a top-level JSON array,
and CSV documents are concatenated with the header row emitted once. Values in
JSON/CSV metrics use up to 10 significant digits; console metrics use 6.

## C++ API

Include the umbrella header `xyo_lint/linter.hpp` (which includes `ast.hpp`,
`issue.hpp`, and `metric.hpp`). All APIs are in `namespace xyo::lint` and avoid
exceptions: loading returns `false` and fills an optional error string.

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

Additional API entry points:

- `parseProjectJson(const std::string& jsonStr, Program& out, std::string* errOut = nullptr)`
- `loadProgramFromSb3Bytes(const uint8_t* data, size_t size, Program& out, std::string* errOut = nullptr)`
- `loadProgramFromFile(const std::string& path, Program& out, std::string* errOut = nullptr)`
- `listFinders(group)` with `"all"`, `"bugs"`, `"smells"`, `"perfumes"` (unknown groups return empty)
- `listMetrics()`
- `formatIssuesConsole/Json/Csv` and `formatMetricsConsole/Json/Csv`

See [`docs/lint.md`](../../docs/lint.md) for the full AST model, finder
semantics, metric formulas, output schemas, and LitterBox compatibility notes.

## Finder and metric summary

Names below are the canonical `snake_case` IDs accepted by `-d`/`-m` and
returned in `Issue::finderName` and `MetricResult::name`.

### Bug finders (47)

| Finder | What it detects |
| --- | --- |
| `ambiguous_custom_block_signature` | Two custom blocks share the same proccode/signature, making calls ambiguous. |
| `ambiguous_parameter_name_used` | A custom block has duplicate parameter names that are referenced. |
| `blocking_if_else` | Both branches of an if/else terminate or stop all scripts, making following blocks unreachable. |
| `call_without_definition` | A `procedures_call` refers to a custom block with no matching definition. |
| `comparing_literals` | A condition compares two constant literals or statically evaluable expressions. |
| `custom_block_with_forever` | A custom block contains an infinite `forever` loop and never returns to its caller. |
| `custom_block_with_termination` | Calls a custom block that unconditionally stops all scripts/terminates the clone, so following caller blocks are unreachable. |
| `endless_recursion` | A custom block calls itself without a terminating condition (or a receive script re-broadcasts its own message). |
| `expression_as_touching_or_color` | A non-sprite/non-color expression is placed in a touching/sensing color slot. |
| `floating_point_comparison` | Exact `=` is used on floating-point properties (position, direction, size, timer, etc.). |
| `forever_inside_if` | A `forever` loop inside an `if` branch means code after the conditional is unreachable. |
| `forever_inside_loop` | A `forever` loop nested inside another loop prevents the outer loop from completing. |
| `hide_without_show` | `looks_hide` is used without any `looks_show` to make the sprite visible again. |
| `illegal_parameter_refactor` | A parameter reference no longer matches its custom block signature after refactoring. |
| `immediate_delete_clone_after_broadcast` | `delete this clone` immediately follows a broadcast, potentially breaking receivers for that clone. |
| `immediate_stop_after_say_think` | A stop/delete-clone immediately follows a say/think block so the bubble is never shown. |
| `inappropriate_handler_delete_clone` | `delete this clone` is used from an event handler that is not valid for clones. |
| `interrupted_loop_sensing` | A blocking timed block inside a loop prevents repeated condition checking. |
| `invalid_actor_blocks` | Stage-only blocks are used on a sprite or sprite-only blocks on the stage. |
| `invalid_number_string` | A numeric slot contains a string that resembles a number but is not a valid numeric literal. |
| `key_set_position` | A key handler sets x/y to fixed values instead of changing position relative to the key press. |
| `message_as_literal` | A broadcast message name is typed as literal text instead of using a message slot. |
| `message_never_received` | A broadcast message is sent but no `when I receive` handler receives it. |
| `message_never_sent` | A `when I receive` handler exists for a message that is never broadcast. |
| `missing_ask` | The `answer` reporter is used even though no `ask and wait` runs before it. |
| `missing_backdrop_switch` | A backdrop-switch handler waits for a backdrop that is never switched to. |
| `missing_clone_call` | A `when I start as a clone` script exists but the sprite never creates a clone. |
| `missing_clone_initialization` | A sprite is cloned but lacks a suitable clone-start or click handler. |
| `missing_erase_all` | Pen drawing is used without an `erase all` to clear previous drawings. |
| `missing_initialization` | A variable/attribute is read before being initialized in a script (high severity). |
| `missing_loop_mouse_position` | The sprite moves/points to the mouse only once instead of continuously in a loop. |
| `missing_loop_sensing` | A sensing condition is checked only once; it should be inside a loop for continuous detection. |
| `missing_pen_down` | Pen drawing operations are used without a `pen down`. |
| `missing_pen_up` | `pen down` is used without a matching `pen up`. |
| `missing_resource` | A referenced costume, backdrop, or sound does not exist in the project resources. |
| `missing_termination` | `repeat until` is missing its boolean termination condition and may loop forever. |
| `missing_wait_until_condition` | `wait until` is missing its boolean condition. |
| `no_working_scripts` | A sprite has only loose blocks and no working event-driven script. |
| `orphaned_parameter` | A custom block body references a parameter that is no longer in its definition. |
| `overwritten_visual_effect` | Two visual-effect changes occur back-to-back without a wait, so the first is overwritten. |
| `parameter_as_literal` | A parameter name is typed as string text instead of using the parameter reporter. |
| `parameter_out_of_scope` | A custom-block parameter reporter is referenced outside its procedure. |
| `recursive_cloning` | A clone-creating script creates clones of itself, which can grow unbounded. |
| `redundant_assignment` | An assignment is overwritten before being read or duplicates an existing assignment. |
| `terminated_loop` | A loop body ends with an unconditional stop block; the loop runs only once and following blocks are skipped. |
| `type_error` | Incompatible value types are compared or inserted into a typed slot. |
| `variable_as_literal` | A variable name is typed as string text instead of using the variable reporter. |

### Smell finders (45 checks: 44 registered names + shared clone engine)

`cloned_code` is the shared clone-detection engine used by `clone_type_1`,
`clone_type_2`, and `clone_type_3`; it is not a separately selectable detector
name. The 44 selectable smell finder names are listed below.

| Smell | What it detects |
| --- | --- |
| `cloned_code` *(shared engine)* | Implementation backing the three clone-type smells; reports under `clone_type_1/2/3`. |
| `ambiguous_parameter_name_unused` | Duplicate/ambiguous parameter names in a custom block that are unused. |
| `busy_waiting` | A `forever` loop contains an `if` that stops all/this script or deletes the clone instead of using `wait until`. |
| `clone_type_1` | Type-1 code clone: exactly duplicated code in scripts or procedures. |
| `clone_type_2` | Type-2 code clone: identical structure with renamed variables/literals. |
| `clone_type_3` | Type-3 code clone: near-miss similar code (high structural similarity). |
| `dead_code` | Loose blocks not attached to any hat or procedure. |
| `delete_clone_in_loop` | `delete this clone` inside a loop can cause repeated or surprising clone deletion. |
| `double_if` | Two consecutive `if` blocks with duplicated conditions/bodies. |
| `duplicate_sprite` | Two sprites with identical scripts/setup (duplicated sprite). |
| `duplicated_script` | The same script appears twice in one sprite. |
| `duplicated_scripts_covering` | Duplicated scripts triggered by the same event/overlapping hat. |
| `empty_control_body` | A control block (if/repeat/forever/...) has an empty body. |
| `empty_custom_block` | A custom block definition has no statements. |
| `empty_parameter` | A required input/parameter slot is left empty (direction, color, or position variants). |
| `empty_project` | The project contains no blocks at all. |
| `empty_script` | An event hat has no statements attached. |
| `empty_sprite` | A sprite contains no blocks. |
| `inappropriate_intimacy` | A script depends too heavily on another sprite's attributes/state. |
| `long_script` | A script has more than 12 blocks (hat/definition counted as 1). |
| `message_naming` | A broadcast message uses a default or non-descriptive/numbered name. |
| `middle_man` | A receive handler just re-broadcasts another message, or a procedure only calls another procedure. |
| `multiple_attribute_modifications` | Consecutive assignments to the same attribute/variable where only the last is visible. |
| `nested_loops` | A loop's body consists of a single nested loop. |
| `pointless_timer_reset` | `reset timer` is called but the timer reporter is never used. |
| `same_variable_different_sprite` | The same variable name is declared/used in multiple sprites. |
| `sequential_actions` | The same consecutive statements are repeated (should use a loop). |
| `sprite_naming` | A sprite uses a default/generic numbered name. |
| `stuttering_movement` | Key-press movement script stutters instead of polling the key in a forever loop. |
| `unnecessary_boolean` | A boolean expression is compared to `true`/`false` or combined redundantly. |
| `unnecessary_if` | Two adjacent `if` blocks have identical then-bodies and can be merged with an `or` condition. |
| `unnecessary_if_after_until` | An `if`/`if-else` after `repeat until` repeats the same condition. |
| `unnecessary_loop` | A loop runs zero or one time and can be removed. |
| `unnecessary_message` | A broadcast immediately after an event hat could be replaced by direct handlers. |
| `unnecessary_move` | A motion block that does not change the sprite position (e.g. move 0 steps). |
| `unnecessary_rotation` | A rotation/turn block that does not change direction (0 or full turns). |
| `unnecessary_size_change` | A size change with no effect (e.g. change by 0 or set to 100%). |
| `unnecessary_stop_script` | `stop this script` at the end of a script is redundant. |
| `unnecessary_time` | A timed block with zero duration (`wait 0`, `glide 0 secs`, say/think 0 secs). |
| `unused_answer` | `ask and wait` is used but the `answer` reporter is never read. |
| `unused_custom_block` | A custom block is defined but never called. |
| `unused_parameter` | A custom block parameter is never used in its body. |
| `unused_variables` | A variable (or list variant) is declared but never referenced. |
| `useless_wait` | A `wait` block at the end of a script has no effect. |
| `variable_initialization_race` | The same variable is initialized by multiple scripts on the same event, causing a race. |

### Perfume finders (29)

| Perfume | What it recognizes |
| --- | --- |
| `ask_and_answer_perfume` | Uses `ask and wait` and consumes the answer. |
| `backdrop_switch` | Uses backdrop-switch events to drive behavior. |
| `boolean_expression` | Uses boolean comparison/logic expressions. |
| `collision` | Reacts to sprite/object collision sensing. |
| `conditional_inside_loop` | Evaluates conditions inside a loop. |
| `controlled_broadcast_or_stop` | Guards a broadcast or stop with a condition. |
| `coordination` | Coordinates multiple scripts through events/broadcasts. |
| `correct_broadcast` | Broadcasts a message that has a receiver. |
| `custom_block_usage` | Defines and calls custom blocks (procedures). |
| `directed_motion` | Uses key presses to control direction/movement. |
| `gliding_motion` | Uses glide blocks for smooth motion. |
| `initialisation_of_looks` | Initializes looks (costume/size/effects) at program start. |
| `initialisation_of_position` | Initializes sprite x/y/direction at program start. |
| `list_usage` | Uses lists and list blocks. |
| `loop_sensing` | Continuously checks sensing conditions inside a loop. |
| `matching_parameter` | Initializes and uses custom-block parameters consistently. |
| `mouse_follower` | Makes a sprite follow the mouse pointer. |
| `movement_in_loop` | Performs movement inside a loop for fluid motion. |
| `nested_conditional_checks` | Uses nested conditionals to express multi-way logic. |
| `nested_loops_perfume` | Uses nested loops intentionally. |
| `object_follower` | Makes a sprite follow another sprite/object. |
| `parallelisation` | Starts multiple scripts from the same event. |
| `responsive_loop_sensing` | Checks input in a loop and reacts promptly without long delays. |
| `say_sound_synchronisation` | Plays a sound together with a say/think bubble. |
| `timer` | Uses a variable as a timer/counter or uses the timer reporter. |
| `used_variables` | Declares/initializes variables that are then used. |
| `useful_position_check` | Uses range comparisons (`<`, `>`, `<=`, `>=`) for floating-point positions. |
| `valid_termination` | Uses a loop with a valid termination condition. |
| `waiting_check_stop` | Waits for a condition before stopping all scripts. |

### Metric extractors (63)

| Metric | Formula / definition |
| --- | --- |
| `block_count` | Total blocks counted with LitterBox `BlockCount` semantics across scripts and procedures (including hats/procedure headers and synthetic wrapper nodes). |
| `statement_count` | Number of statement/event/procedure blocks (excludes expression-only scripts and nested expression nodes). |
| `avg_block_statement_count` | `block_count / statement_count` (0 if no statements). |
| `avg_line_width_count` | Mean rendered ScratchBlocks line width per line, rounded to 2 decimals. |
| `avg_variable_length_count` | Mean Java/UTF-16 string length of distinct variable and list names referenced in code (0 if none). |
| `backdrop_count` | Number of costumes on the stage target. |
| `boolean_operation_count` | Number of `operator_and`, `operator_or`, and `operator_not` blocks. |
| `category_entropy` | Sum over script/procedure units of the base-2 Shannon entropy of block-category distributions (8 categories), negated so higher means more varied categories. |
| `cohesion` | Sum over units of `distinct_categories_present / block_count_in_unit`. |
| `ct_score_average` | `ct_score / 7` (mean of the seven CT dimension scores). |
| `ct_score` | Sum of the seven computational-thinking dimension scores. |
| `ct_score_abstraction` | 0–3 score: 1 for multiple scripted actors, 2 for procedures, 3 for clone-start scripts. |
| `ct_score_data_representation` | 0–3 score based on basic motion/looks blocks (1), variable modification blocks (2), and list operations (3). |
| `ct_score_flow_control` | 0–3 score: 1 for multi-statement scripts or nested bodies, 2 for repeat/forever loops, 3 for repeat-until loops. |
| `ct_score_logic` | 0–3 score: 1 for `if`, 2 for `if/else`, 3 for boolean operators (`and`/`or`/`not`). |
| `ct_score_parallelization` | 0–3 score from multiple scripts sharing an event: flag (1), key/click (2), broadcast/backdrop/attribute or higher events (3). |
| `ct_score_synchronization` | 0–3 score: 1 for wait, 2 for broadcast/receive/stop, 3 for wait-until/broadcast-and-wait/backdrop event. |
| `ct_score_user_interactivity` | 0–3 score from user input: flag (1), key/mouse/ask/answer (2), loudness or mouse-targeted motion/sensing (3). |
| `control_block_count` | Number of blocks in the control category. |
| `costume_count` | Total number of costumes across non-stage sprites. |
| `events_block_count` | Number of blocks in the events category. |
| `halstead_difficulty` | `D = (n1 / 2) * (N2 / n2)`, where `n1` unique operators, `n2` unique operands, `N2` total operands (0 if `n2 = 0`). |
| `halstead_effort` | `E = V * D` using Halstead length, vocabulary, volume, and difficulty. |
| `halstead_length` | `N = N1 + N2` (total operators plus operands). |
| `halstead_size` | Halstead vocabulary `n = n1 + n2` (unique operators plus unique operands). |
| `halstead_volume` | `V = N * log2(n)` (0 if vocabulary is empty). |
| `hat_count` | Number of event hat blocks (excluding `procedures_definition`). |
| `interprocedural_cyclomatic_complexity` | Program/procedure CFG cyclomatic complexity `E - V + 2` plus the number of logical `and`/`or` operators. |
| `interprocedural_slice_coverage` | Average fraction of statements in backward slices over all defineables, computed on the interprocedural CFG/PDG. |
| `length_longest_script` | Maximum block/statement count among scripts and procedures (hat or `define` counts as 1). |
| `list_block_count_only_direct_list` | Count of list-typed blocks and list literal slots used directly in scripts/procedures. |
| `literal_count` | Count of numeric, string, key, and similar literal slots in scripts (excluding colors and variable/list identifiers). |
| `looks_block_count` | Number of non-shadow `looks_*` blocks. |
| `max_block_statement_count` | Maximum estimated block count of a single statement/expression (including its expression subtree). |
| `max_line_width_count` | Maximum rendered ScratchBlocks line width (UTF-16 columns) across all scripts/procedures. |
| `max_nested_block_count` | Maximum nesting depth of `if`/`if-else`/`repeat`/`forever`/`repeat-until` blocks. |
| `max_stacked_statement_count` | Maximum length of a "stacked" sequence of side-effecting statements before a reset/branch (LitterBox stacked-statement heuristic). |
| `max_variable_length_count` | Maximum UTF-16 string length among distinct variable/list names referenced in code. |
| `most_complex_script` | Maximum `1 +` count of complex control blocks (`if`, `if-else`, `wait-until`, `repeat-until`, `forever`, `repeat`) in a script or procedure. |
| `motion_block_count` | Number of non-shadow `motion_*` blocks. |
| `music_block_count` | Number of music extension blocks (`music_*`). |
| `my_blocks_block_count` | Number of procedure definitions, calls, and argument reporters (`procedures_*`, `argument_reporter_*`). |
| `operators_block_count` | Number of non-shadow `operator_*` blocks. |
| `pen_block_count` | Number of non-shadow `pen_*` blocks. |
| `procedure_count` | Number of `procedures_definition` blocks. |
| `using_pen` | `min(1, pen_block_count)` — 1 if the project uses pen blocks, else 0. |
| `say_hello_block_count` | Number of `looks_say` blocks whose literal message is exactly `"Hello!"`. |
| `script_count` | Number of top-level scripts (excluding procedure definitions and reporter-only loose scripts). |
| `sensing_block_count` | Number of non-shadow `sensing_*` blocks. |
| `slice_coverage` | Average slice coverage from the CFG/PDG slice profile (mean fraction of statements per defineable slice). |
| `slice_overlap` | Average overlap between slices per defineable (`slice intersection / slice size`). |
| `slice_tightness` | Intersection size of the defineable slices divided by script length. |
| `sound_block_count` | Number of non-shadow `sound_*` blocks. |
| `sprite_count` | Number of non-stage targets. |
| `text_to_speech_block_count` | Number of `text2speech_*` extension blocks. |
| `token_entropy` | Base-2 Shannon entropy of the token multiset produced by the LitterBox-compatible tokenizer. |
| `translate_block_count` | Number of `translate_*` extension blocks. |
| `undefined_block_count` | Number of reachable non-shadow blocks whose opcode is not in the known opcode table. |
| `variable_count` | Number of distinct variable/list identifiers referenced or declared in blocks. |
| `variables_block_count_only_direct_variable` | Number of direct variable use sites (variable literal slots in non-list blocks). |
| `variables_block_count` | Number of variable/list-related blocks and identifiers (LitterBox `VariablesBlockCount`). |
| `weighted_method_count` | Weighted script complexity: 1 per script/procedure plus 1 per complex control block; includes loose non-expression roots. |
| `weighted_method_count_strict` | Same weighting but excludes loose scripts/expression roots (strict variant). |

## Benchmark

The lint benchmark compares `xyo-lint` standalone latency/throughput and,
when LitterBox is available, upstream LitterBox on identical fixtures.

```sh
# 1. Build xyo-lint in Release
cmake -S packages/linter -B packages/linter/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build packages/linter/build -j

# 2. Run the benchmark
node benchmarks/lint/run.mjs

# Options
node benchmarks/lint/run.mjs --help
node benchmarks/lint/run.mjs --runs 15
node benchmarks/lint/run.mjs --xyo-bin ./packages/linter/build/xyo-lint
node benchmarks/lint/run.mjs --no-litterbox
node benchmarks/lint/run.mjs --litterbox-jar path/to/Litterbox.full.jar
node benchmarks/lint/run.mjs --build-litterbox
node benchmarks/lint/run.mjs --update-repos
node benchmarks/lint/run.mjs --out-dir benchmarks/lint
```

- Fixtures: deterministic synthetic `.sb3` projects at small/medium/large
  sizes (50 / 500 / 5000 blocks) are generated under `benchmarks/.work/lint/`;
  if `benchmarks/.repos/LitterBox` is present, its top-level JSON test fixtures
  are also run as a `real-fixtures` directory workload.
- For each workload the script runs `xyo-lint check --detectors all <path>`
  and `xyo-lint stats --metrics all <path>`, records a cold invocation, discards
  one warmup, then measures `--runs` (default 7) warm invocations and reports
  median/P95, ops/sec, and blocks/sec.
- Optional LitterBox comparison runs `java -jar <litterbox.jar> check --path
  <path> --detectors all` and `java -jar <litterbox.jar> stats --path <path>`
  with the same measurement loop (JVM startup included). It requires Java and a
  built LitterBox jar; use `--litterbox-jar`, `LITTERBOX_JAR`, or
  `--build-litterbox` (Maven + JDK 21+). `--no-litterbox` skips it.
- Results are written to `benchmarks/lint/results.json` and
  `benchmarks/lint/results.md` (or `--out-dir`).

## Tests

```sh
ctest --test-dir packages/linter/build --output-on-failure
```

`xyo-lint-tests` covers registry uniqueness and counts, representative bug,
smell, and perfume detections, metric extraction and selection, formatters,
and detector group selection.
