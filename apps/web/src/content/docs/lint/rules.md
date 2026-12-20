---
title: Rules
description: Complete reference of all xyo-lint bug finders, smell finders, and perfume finders with canonical LitterBox names.
---

`xyo-lint` classifies findings into three LitterBox categories:

| Category | `Issue::type` | Meaning | Selection |
| --- | --- | --- | --- |
| **Bug** | `BUG` | Code that is likely wrong or cannot behave as intended. | `bugs` group, `default`, `all`, or by name |
| **Smell** | `SMELL` | Code that runs but is hard to maintain, understand, or edit. | `smells` group, `default`, `all`, or by name |
| **Perfume** | `PERFUME` | Positive program-structure patterns that demonstrate good Scratch practice. | `perfumes` group, `all`, or by name |

Each finder has a canonical `snake_case` name used by `-d`/`--detectors`, `xyo-lint list`, and `Issue::finderName`. The `Issue::hint` field uses LitterBox's canonical hint keys: many issues use the finder name itself, while variants use keys such as `blocking_if_else_inside_loop`, `endless_recursion_procedure`, `endless_recursion_broadcast`, `busy_waiting_all`/`_clone`/`_script`, `unused_variables_list`, `middle_man_broadcast`/`_procedure`, `loop_zero`/`loop_one`, `empty_parameter_direction`/`_color`/`_position`, `multiple_attribute_modifications_custom`/`_saythink`, `unnecessary_if_after_until_else`, and timed-statement variants such as `unnecessary_wait`/`_glide`/`_glide_xy`/`_think`/`_say`. Hints are keys, not translated prose; join them with LitterBox's translation tables if you need display text.

Every finder declares a default severity (`LOW`, `MEDIUM`, or `HIGH`); some variant findings override severity and/or hint while sharing the finder ID. `--ignore-loose-blocks` (`LintOptions::ignoreLooseBlocks`) asks finders to skip loose/unattached script roots; finders whose subject is loose blocks (such as `dead_code` and `no_working_scripts`) remain consistent with LitterBox behavior.

## Bugs (47 finders)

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

## Smells (44 finders + shared clone engine)

`cloned_code` is the shared clone-detection engine backing `clone_type_1`, `clone_type_2`, and `clone_type_3`. It is not a separately selectable detector name; the 44 selectable smell finder names are listed below (45 smell checks in total including the shared engine).

| Smell | What it detects |
| --- | --- |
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

### Shared clone detection engine

| Name | What it provides |
| --- | --- |
| `cloned_code` | Implementation backing the three clone-type smells; reports under `clone_type_1`, `clone_type_2`, and `clone_type_3`. Type 1 requires exact script equality, Type 2 ignores literal values and field values (renamed variables/messages/literals), and Type 3 accepts near-miss similarity `>= 0.85` with a length ratio `>= 0.8`. |

## Perfumes (29 finders)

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

## Selecting finders

`-d`/`--detectors` accepts comma- or whitespace-separated tokens combined as a union:

- `all` — every bug, smell, and perfume finder (default);
- `default` — bugs + smells only (no perfumes);
- `bugs`, `smells`, `perfumes` — category groups;
- exact finder names — selected individually.

```sh
# Bugs and smells only
./xyo-lint check -d default project.sb3

# Include perfumes
./xyo-lint check -d bugs,smells,perfumes project.sb3

# Specific finders
./xyo-lint check -d endless_recursion,message_never_sent project.sb3

# Discover names
./xyo-lint list bugs
./xyo-lint list smells
./xyo-lint list perfumes
```

The CLI rejects unknown finder names with exit code `1`; the C++ API ignores unknown names. See the [CLI Reference](/lint/cli/) for output formats and the [API Reference](/lint/api/) for the `Issue`/`IssueFinder` types.
