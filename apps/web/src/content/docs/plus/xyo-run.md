---
title: xyo run
description: Run a Scratch project headlessly or in an SDL2 window with the unified xyo command.
---

`xyo run` starts a Scratch project (`.sb3` or `.sb2`) with [xyo-cpp](/vm/). It is the fastest way to run a Scratch project in the world.

By default, `xyo run` executes headlessly. Pass `--window` to open an SDL2 window with monitors, speech bubbles, pen, audio, and mouse/keyboard input.

```text
xyo run <project.sb3> [--headless | --window] [--frames N] [--aot obj]
        [--jit hotspot|eager|off] [--jit-lazy auto|on|off] [--danger]
        [--block-count] [--fps N] [--print-list NAME]
        [--scale N] [--turbo] [--gpu-realtime ray|path]
        [--high-quality-pen] [--render-scale N]
        [--hot-save FILE] [--hot-load FILE] [--hot-save-frame N]
```

> `xyo play <project.sb3> ...` is kept as a compatibility alias for `xyo run --window <project.sb3> ...`.

## Execution mode

| Option | Effect |
| --- | --- |
| `--headless` | Run without a window (default for `xyo run`). |
| `--window` | Run in an SDL2 window with full graphics, audio, and input (default for `xyo play`). |

## Headless & general options

| Option | Effect |
| --- | --- |
| `--frames N` | Stop after `N` steps. Without it, the project runs until its threads finish. |
| `--fps N` | Pace each step to `1/N` seconds. Defaults to `0` (as fast as possible) in headless mode, and `30` in window mode. |
| `--print-list NAME` | Print each not-yet-printed element of the stage list `NAME` to stdout, one per line, once per frame. Other log output goes to stderr. Useful for observing projects headlessly. |
| `--aot obj` | Load a precompiled AOT object (see [`xyo aot`](/plus/xyo-aot/)) for this project instead of JIT-compiling it. |
| `--hot-save FILE` | Save an interpreter checkpoint (also on `F5` / at exit in window mode). Switches to interpreter mode because native fiber stacks cannot be serialized. |
| `--hot-load FILE` | Resume from a checkpoint saved with `--hot-save`. |
| `--hot-save-frame N` | Save a checkpoint and exit after `N` frames. |
| `--block-count` | Print the exact interpreter block count (`XYO_BLOCK_COUNT=1`). Incompatible with `--aot` and Mega. |

## Window options (`--window` / `xyo play`)

| Option | Effect |
| --- | --- |
| `--scale N` | Window/render scale (default `2`). |
| `--turbo` | Turbo mode: run as fast as possible rather than pacing to the project frame rate. |
| `--render-scale N` | Internal render scale from `0.25` to `1.0` (`XYO_RENDER_SCALE`), using a DLSS-style upscaler below `1.0`; `1.0` is a byte-identical passthrough. |
| `--high-quality-pen` | Draw the pen layer at display pixel resolution (`XYO_HIGH_QUALITY_PEN=1`). |
| `--gpu-realtime ray\|path` | Experimental GPU compute rendering for ray/path projects. |

Set `XYO_PLAY_PROFILE=/path/to/log.csv` to write a per-frame profile log in window mode.

## Runtime flags

`xyo run` also accepts the shared JIT, scheduling, and runtime flags (`--jit`, `--jit-lazy`, `--mega`/`--no-mega`, `--danger`, `--list-limit`, `--string-*`, `--opt-all`). See [Runtime Flags](/plus/runtime-flags/) for details.

## Examples

```sh
# Run headlessly as fast as possible
xyo run project.sb3

# Run in a 2x window at 30 fps
xyo run project.sb3 --window

# Run headlessly for 90 frames and print a stage list
xyo run project.sb3 --frames 90 --print-list output

# Run in a window with turbo mode and high-quality pen
xyo run project.sb3 --window --turbo --high-quality-pen
```
