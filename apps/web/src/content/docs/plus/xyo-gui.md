---
title: xyo gui
description: Browse Scratch projects by thumbnail, run them, or export standalone AOT executables from the Qt Quick desktop launcher.
---

`xyo gui` opens the Qt Quick (Qt 6) desktop launcher packaged in `packages/plus`. Running `xyo` with no arguments opens the launcher as well.

```text
xyo                # no arguments opens the launcher
xyo gui [dir]      # open a specific folder
```

## Startup folder

When `dir` is omitted, the startup folder is chosen in this order:

1. The `dir` given on the command line.
2. The `XYO_PROJECT_DIR` environment variable, if set and non-empty.
3. The current directory, if it contains a `.sb3` or `.sb2` project.
4. Your home directory.

```sh
XYO_PROJECT_DIR=~/scratch-projects xyo gui
```

## Browse projects

The launcher lists a folder as a grid of cards — directories first, then `.sb3` and `.sb2` files in name order. Each card shows a stage thumbnail composited lazily on a worker pool.

- **Click** to select; **double-click** or **Enter** to open a folder or run a project.
- **`/`** or **`Ctrl+F`** starts an incremental search filter over the current folder.
- Arrow keys move selection across the grid (`Home`/`End` jump to the ends); the sort control toggles between name order and most-recently-used.
- Recently opened projects (top 5) and run settings (scale, fps, JIT mode, lazy mode, GPU realtime, turbo, danger, and theme) are persisted between launches. `danger` resets to off on every launch.

Thumbnails are cached under `$XDG_CACHE_HOME/xyo/thumbs` (or `~/.cache/xyo/thumbs`) and automatically invalidated when a project changes.

## AOT Run and AOT Export

In JIT-capable builds, the inspector panel provides two ahead-of-time actions:

- **AOT Run** — precompiles the selected project to a temporary AOT object and plays it through the AOT path, then returns to the launcher.
- **AOT Export** — writes a standalone executable next to the project (`<name>` or `<name>-aot`), equivalent to [`xyo aot -o`](/plus/xyo-aot/).

## Qt 6 dynamic linking (LGPL)

Qt is licensed under the LGPL, so the launcher is only linked **dynamically** against shared Qt 6 libraries (`Quick`, `Qml`, `Gui`). If shared Qt 6 is unavailable or `XYO_STATIC=ON` is set, only the launcher is disabled while all other CLI subcommands continue to work.

## Automated verification

The launcher supports scripted, non-interactive verification via environment variables:

| Variable | Effect |
| --- | --- |
| `XYO_GUI_ACTIONS` | Comma-separated action list executed in order, then exits. |
| `XYO_GUI_SHOT=path.ppm` | Save the launcher window as a PPM image on exit. |
| `XYO_GUI_EXIT_FRAMES=N` | Exit after roughly `N` UI frames (~30 ms each). |
| `XYO_GUI_DEBUG=1` | Log selection, export, and run options to stderr. |

```sh
XYO_GUI_ACTIONS="home,export" \
XYO_GUI_SHOT=launcher.ppm \
XYO_GUI_DEBUG=1 \
xyo gui path/to/projects
```
