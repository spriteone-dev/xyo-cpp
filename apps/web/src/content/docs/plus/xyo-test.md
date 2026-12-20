---
title: xyo test
description: Run Scratch test fixtures and tally pass/fail assertions with xyo test.
---

`xyo test` runs a single Scratch fixture — or every `.sb3`, `.sb2`, and `.sb` file in a directory — and tallies assertions reported through `say` blocks.

```text
xyo test <fixture.sb3|dir> [--aot obj] [--jit hotspot|eager|off]
         [--jit-lazy auto|on|off] [--danger] [--mega | --no-mega]
```

## How assertions work

Inside a test fixture, `say` blocks drive the test harness:

- `say "pass …"` — records a passing assertion.
- `say "fail …"` — records a failing assertion.
- `say "end"` — marks fixture completion.

`xyo test` prints a `not ok` line for each failing file and a summary (`N files, P passed, F failed; assertions: …`), exiting non-zero if any assertion failed or a fixture never reached `end`.

## JIT default

Unless you pass `--jit` (or set `XYO_JIT_MODE`), `xyo test` defaults to the **Mega** preset (or **eager** JIT when Mega is disabled) so the fully compiled path is exercised against the interpreter.

## Options

| Option | Effect |
| --- | --- |
| `--aot obj` | Load a precompiled AOT object instead of JIT-compiling the fixture. |
| `--jit hotspot\|eager\|off` | Select JIT mode (`XYO_JIT_MODE`). |
| `--jit-lazy auto\|on\|off` | Select lazy per-procedure compilation (`XYO_JIT_LAZY_MODE`). |
| `--danger` | Disable the 500 ms per-thread warp time budget (`XYO_DANGER=1`). |
| `--mega` / `--no-mega` | Explicitly enable or disable the Mega scheduler preset (`XYO_JIT_MEGA`). |

See [Runtime Flags](/plus/runtime-flags/) for the full list of shared runtime options.

## Examples

```sh
# Run a single test fixture
xyo test tests/fixtures/execute/math.sb3

# Run every fixture in a directory using the interpreter only
xyo test tests/fixtures/execute/ --jit off
```
