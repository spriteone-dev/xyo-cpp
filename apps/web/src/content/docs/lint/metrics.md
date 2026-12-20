---
title: Metrics
description: Complete reference of all 63 LitterBox-compatible metric extractors in xyo-lint and their formulas.
---

`xyo-lint stats` (or `metrics`) extracts **63 metrics** whose keys and definitions follow LitterBox. Each extractor is a pure function of the parsed `Program` and returns a `MetricResult { std::string name; double value; }`. Strings use Java/UTF-16 length semantics (`utf16Length`) to match LitterBox's `String.length()`, and empty denominators return `0` rather than `NaN`.

Select metrics with `-m`/`--metrics` (comma- or whitespace-separated names, or `all`) and list them with `xyo-lint list metrics`. The CLI rejects unknown metric names with exit code `1`; `extractMetrics` ignores unknown names.

## Counting and size metrics

| Metric | Formula / definition |
| --- | --- |
| `block_count` | Total blocks counted with LitterBox `BlockCount` semantics across scripts and procedures (including hats/procedure headers and synthetic wrapper nodes). |
| `statement_count` | Number of statement/event/procedure blocks (excludes expression-only scripts and nested expression nodes). |
| `avg_block_statement_count` | `block_count / statement_count` (`0` if `statement_count = 0`). |
| `sprite_count` | Number of targets with `isStage == false`. |
| `costume_count` | Total number of costumes across non-stage sprites. |
| `backdrop_count` | Number of costumes on the stage target. |
| `script_count` | Number of top-level non-procedure scripts, excluding loose reporter-only scripts. |
| `procedure_count` | Number of `procedures_definition` blocks. |
| `hat_count` | Number of event hat blocks in top-level scripts, excluding `procedures_definition`. |
| `length_longest_script` | Maximum block/statement count among scripts and procedures (hat or `define` counts as 1). |
| `most_complex_script` | Maximum `1 +` count of complex control blocks (`if`, `if-else`, `wait-until`, `repeat-until`, `forever`, `repeat`) in a script or procedure. |
| `max_block_statement_count` | Maximum estimated block count of a single statement/expression (including its expression subtree), following LitterBox `MaxBlockStatementCount`. |
| `max_nested_block_count` | Maximum nesting depth of `if`/`if-else`/`repeat`/`forever`/`repeat-until` blocks. |
| `max_stacked_statement_count` | Maximum length of a "stacked" sequence of side-effecting statements before a reset/branch (LitterBox stacked-statement heuristic). |
| `avg_line_width_count` | Mean rendered ScratchBlocks line width per line (`utf16Length`), rounded to 2 decimals (HALF_UP). |
| `max_line_width_count` | Maximum rendered ScratchBlocks line width (UTF-16 columns) across all scripts/procedures. |
| `token_entropy` | Base-2 Shannon entropy `H = -Σ p_i log2(p_i)` of the token multiset produced by the LitterBox-compatible tokenizer. |

## Category and coupling metrics

Program units are scripts and procedures. Category counts use LitterBox's block categories (events, sound, motion, looks, control, sensing, variables/data, operators), respecting its visitor rules for looks-blocked contexts and similar overrides.

| Metric | Formula / definition |
| --- | --- |
| `control_block_count` | Number of blocks in the control category. |
| `events_block_count` | Number of blocks in the events category. |
| `motion_block_count` | Number of non-shadow `motion_*` blocks. |
| `looks_block_count` | Number of non-shadow `looks_*` blocks. |
| `sound_block_count` | Number of non-shadow `sound_*` blocks. |
| `sensing_block_count` | Number of non-shadow `sensing_*` blocks. |
| `operators_block_count` | Number of non-shadow `operator_*` blocks. |
| `variables_block_count` | Number of variable/list-related blocks and identifiers with LitterBox `VariablesBlockCount` visitor rules (direct variable statements and list blocks, nested list index/value operands, etc.). |
| `variables_block_count_only_direct_variable` | Number of direct variable use sites (variable literal slots in non-list blocks), excluding nested list/index wrapper double counting. |
| `list_block_count_only_direct_list` | Count of direct list blocks and list literal uses under LitterBox `ListUseCount` rules. |
| `boolean_operation_count` | Number of `operator_and`, `operator_or`, and `operator_not` blocks. |
| `literal_count` | Count of numeric, string, key, and similar literal slots/nodes in scripts using LitterBox `LiteralCount` rules (excluding colors and variable/list identifiers; menu literal values may be counted). |
| `pen_block_count` | Number of non-shadow `pen_*` blocks. |
| `music_block_count` | Number of `music_*` extension blocks. |
| `text_to_speech_block_count` | Number of `text2speech_*` extension blocks. |
| `translate_block_count` | Number of `translate_*` extension blocks. |
| `my_blocks_block_count` | Number of `procedures_definition`, `procedures_call`, and argument reporter blocks (`procedures_*`, `argument_reporter_*`). |
| `undefined_block_count` | Number of reachable non-shadow blocks whose opcode is not in the known opcode table. |
| `say_hello_block_count` | Number of `looks_say` blocks whose literal message is exactly `"Hello!"`. |
| `using_pen` | `min(1, pen_block_count)` — `1` if the project uses pen blocks, else `0`. |
| `category_entropy` | Sum over script/procedure units of the base-2 Shannon entropy of block-category distributions. For each unit `u`, `H_u = -Σ_{c=1..8} p_c log2(p_c)` with `p_c = category_count_c / unit_block_count`; result = `Σ_u H_u`. |
| `cohesion` | Sum over units of `distinct_categories_present / block_count_in_unit`. |

## Halstead metrics

The Halstead analyzer traverses scripts, procedures, events, statements, and expressions, collecting operator and operand occurrences with LitterBox's normalization of literals, variables, menus, keys, costumes, sounds, broadcasts, and procedure codes. Let `n1` = unique operators, `n2` = unique operands, `N1` = total operators, and `N2` = total operands.

| Metric | Formula / definition |
| --- | --- |
| `halstead_length` | `N = N1 + N2` (total operators plus operands). |
| `halstead_size` | `n = n1 + n2` (Halstead vocabulary, unique operators plus unique operands). |
| `halstead_volume` | `V = N * log2(n)`; `0` if `n = 0`. |
| `halstead_difficulty` | `D = (n1 / 2) * (N2 / n2)`; `0` if `n2 = 0`. |
| `halstead_effort` | `E = V * D`. |

## Computational-thinking (CT) metrics

Each dimension is an integer score `0..3` (unless summed/averaged), computed with Dr. Scratch-style rules matching LitterBox.

| Metric | Scoring rule |
| --- | --- |
| `ct_score_abstraction` | Max of: `1` if more than one actor has scripts; `2` if any procedure definition exists; `3` if a clone-start script exists. |
| `ct_score_data_representation` | Max of: `1` for basic motion/looks blocks (movement, looks, costumes/backdrops, say/think, effects, pen group); `2` for variable modification/show/hide blocks (`set`/`change`/`show`/`hide variable`); `3` for list operations (`add`, `delete`, `insert`, `replace`, `length`, `item`, `contains`, show/hide list). |
| `ct_score_flow_control` | Max of: `1` for multi-statement scripts or sub-stacks (and nestable control with non-empty body); `2` for `repeat`/`forever`; `3` for `repeat_until`. |
| `ct_score_logic` | Max of: `1` for `if`; `2` for `if/else`; `3` for `and`/`or`/`not` boolean operators (operators stop recursion so nested logic does not inflate other checks). |
| `ct_score_parallelization` | Max over duplicate event keys: green flag duplicates → `1`; same key or sprite/stage click duplicates → `2`; same received message, backdrop, attribute-above-value, or third+ same event → `3`. |
| `ct_score_synchronization` | Max of: `1` for `wait`; `2` for `broadcast`, receive, `stop`; `3` for `wait_until`, `broadcast_and_wait`, backdrop-switch event. |
| `ct_score_user_interactivity` | Max of: `1` for green flag; `2` for key press, sprite/stage click, mouse down/position, `ask and wait`, `answer`, or mouse-targeted goto/glide/point/touching/distance-to; `3` for loudness event. |
| `ct_score` | Sum of the seven dimension scores above. |
| `ct_score_average` | `ct_score / 7`. |

## Complexity, slice, and graph metrics

xyo-lint builds a program CFG with entry/exit, procedure/call-return edges, message receivers, clone handlers, and event roots, then derives control, data, and time dependences and slices. `SliceAnalyzer` models CFG nodes for statements, events, attributes, messages, clones, procedure calls/returns, and builds PDG edges from control dependence (immediate postdominators), data dependence (reaching definitions), and time dependence (delay propagation from timed nodes). Backward/forward slices follow PDG predecessors/successors over statement nodes.

| Metric | Formula / definition |
| --- | --- |
| `interprocedural_cyclomatic_complexity` | `E - V + 2` on the interprocedural CFG (procedure calls, clone/broadcast/event edges included) plus the number of logical `and`/`or` operators. |
| `interprocedural_slice_coverage` | Average fraction of statements in backward slices over all defineables, computed on the interprocedural CFG/PDG: build per-script CFG and PDG, group statements by defineable, compute backward/forward slice iterations (last-reference backward slice union earliest-definition forward slice), and average `slice_size / method_length` over defineables, summing repeated keys per script. |
| `slice_coverage` | For each defineable slice, `|slice| / script_length`; average over all defineable slices (`0` if none/empty). |
| `slice_overlap` | Average overlap between slices per defineable: pairwise slice intersection length divided by each slice size (`0` if none). |
| `slice_tightness` | `|intersection of all defineable slices| / script_length` (`0` if script is empty). |
| `weighted_method_count` | Weighted script complexity: `1` per script/procedure plus `1` per complex control block; includes loose non-expression roots. |
| `weighted_method_count_strict` | Same weighting but excludes loose scripts/expression roots (strict variant). |

## Variable metrics

| Metric | Formula / definition |
| --- | --- |
| `avg_variable_length_count` | Mean UTF-16 string length of distinct variable and list names referenced in code (fields `VARIABLE`/`LIST`, variable/list literals, variable/list reporters, and non-fixed `sensing_of` properties); `0` if the set is empty. |
| `max_variable_length_count` | Maximum UTF-16 string length among distinct variable/list names referenced in code. |
| `variable_count` | Number of distinct variable and list identifiers referenced or declared in reachable script/procedure blocks. |

## Usage

```sh
# All metrics as console text
./packages/linter/build/xyo-lint stats project.sb3

# All metrics as CSV
./packages/linter/build/xyo-lint stats --metrics all --format csv project.sb3

# Selected metrics as JSON
./packages/linter/build/xyo-lint metrics -m block_count,statement_count,halstead_volume -f json project.sb3

# List every metric name
./packages/linter/build/xyo-lint list metrics
```

Console metric values use 6 significant digits; JSON and CSV metric values use up to 10 significant digits. See the [CLI Reference](/lint/cli/) for output schemas and the [API Reference](/lint/api/) for `extractMetrics` and `MetricOptions`.

## Compatibility notes

- Metric keys and formulas follow LitterBox's `metrics` package, including Java/UTF-16 string-length semantics, AST-node counting overrides, and CT scoring tables.
- CFG/PDG-based metrics and `token_entropy` reconstruct their own graph/token models over the Scratch block graph because LitterBox's Java graph classes are not present; they implement the same definitions.
- All result values are `double`, matching LitterBox's `double calculateMetric(...)` API.
- mBlock/robot-specific metrics and LLM features are outside xyo-lint's scope.
