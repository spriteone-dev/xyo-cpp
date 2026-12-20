---
title: xyo wasm
description: Compile a Scratch green-flag script to a standalone WebAssembly module.
---

`xyo wasm` compiles a single green-flag script from a Scratch project into a standalone WebAssembly module.

```text
xyo wasm <project.sb3> -o <out.wasm> [--script ID]
         [--backend binaryen|builtin] [--opt 0|1|2|3] [--metadata FILE]
```

## Module ABI

The generated `.wasm` module:

- Imports `env.memory`.
- Exports `f(i32) -> i32`, operating over a slot array in linear memory.

A metadata JSON file is written alongside the output (`<out.wasm>.json` by default, or the path passed to `--metadata`), recording the selected target and script.

## Options

| Option | Effect |
| --- | --- |
| `-o <out.wasm>` | Output path for the compiled WebAssembly module. |
| `--script ID` | Select a specific green-flag script by its top block ID (required when a project has multiple supported green-flag scripts). |
| `--backend binaryen\|builtin` | Choose the WASM emitter (`binaryen` by default, or `builtin`). |
| `--opt 0\|1\|2\|3` | Optimization level (default `1`). |
| `--metadata FILE` | Path for the generated metadata JSON file (default `<out.wasm>.json`). |

Scripts containing blocks that the WASM backend cannot lower are rejected rather than silently miscompiled — use [`xyo run`](/plus/xyo-run/) for those projects.

## Examples

```sh
xyo wasm compute.sb3 -o compute.wasm --opt 2
xyo wasm multi.sb3 -o script.wasm --script top_block_id --backend builtin
```
