---
title: Desktop Launcher
description: Browse Scratch projects by thumbnail, run them, or export standalone AOT executables from the Qt Quick launcher in packages/plus.
---

The desktop launcher is the Qt Quick (Qt 6) graphical front end packaged by `packages/plus`. It lets you pick a Scratch project with the mouse or keyboard, play it, run an ahead-of-time-compiled copy, or export a standalone executable — without typing a command. The same binary also provides every headless subcommand in the [CLI Reference](/plus/cli/); the launcher is just another entry point into it.

## Start it

```sh
xyo                # no arguments opens the launcher
xyo gui [dir]      # open a specific folder
```

With no `dir` argument, the startup folder is chosen in this order:

1. The `dir` given on the command line.
2. The `XYO_PROJECT_DIR` environment variable, if set and non-empty.
3. The current directory, if it contains a `.sb3`/`.sb2` project.
4. Your home directory.

```sh
XYO_PROJECT_DIR=~/scratch-projects xyo gui
```

## Qt 6 is dynamically linked (LGPL)

Qt is licensed under the LGPL, so the launcher is only ever linked **dynamically** against shared Qt 6 libraries (`libQt6Core`, `libQt6Gui`, `libQt6Qml`, `libQt6Quick` on Linux; the corresponding DLLs/dylibs elsewhere). The build looks for a shared Qt 6 with the Quick, Qml, and Gui components:

- If a shared Qt 6 Quick is found, the launcher is enabled (`XYO_QT=ON` by default).
- If Qt 6 is missing, static, or built without Quick, the build prints a message and disables just the launcher: `xyo gui` reports that Qt 6 is not available, while every other subcommand (`run`, `test`, `aot`, `minify`, …) keeps working.
- A fully static build (`XYO_STATIC=ON`) never links Qt, for the same licensing reason.

In release packages the required Qt libraries are shipped next to the executable (and, on Windows, the licenses are in `THIRD-PARTY-NOTICES.txt`), so the DLLs/.so files can be replaced with another Qt 6 build. On Linux, the runtime packages are typically `libqt6qml6` and `libqt6quick6` (from `qt6-declarative-dev`). Playing a project from the launcher additionally needs an SDL2 build, the same as `xyo play`.

## Browse projects

The launcher lists a folder as a grid of cards, directories first, then `.sb3` and `.sb2` project files in name order. Each project card shows a real thumbnail: the stage background with the visible sprites composited from the `.sb3`, decoded lazily on a worker pool.

- **Click** to select. **Double-click** or **Enter** opens a folder or runs a project.
- **Run** plays the selected project in a window.
- Pressing **`/`** or **`Ctrl+F`** starts an incremental search filter over the current folder.
- Navigation buttons go up a level, back, and forward; **Browse home** and the bundled **examples** folder are one click away.
- Arrow keys move the selection across the grid (`Home`/`End` jump to the ends), and the sort control toggles between name order and most-recently-used.
- Projects you open are remembered (the five most recent), and the run settings — scale, fps, JIT mode, lazy mode, GPU realtime mode, turbo, danger, and theme — are persisted between launches.

The settings dialog corresponds to the CLI flags of the same name: JIT mode (`HotSpot`/`Eager`/`OFF`), lazy compilation (`auto`/`on`/`off`), GPU realtime (`off`/`ray`/`path`), turbo, and danger. Danger is reset to off at every launch on purpose.

## Thumbnails

Thumbnails are cached on disk so a folder of projects does not re-decode every stage on each visit:

- Cache directory: `$XDG_CACHE_HOME/xyo/thumbs`, or `~/.cache/xyo/thumbs` when `XDG_CACHE_HOME` is unset.
- Each entry is keyed by the project's path, modification time, size, and thumbnail dimensions, so a changed project gets a fresh thumbnail automatically.
- Deleting the directory is always safe; the launcher simply regenerates entries.

## AOT Run and AOT Export

Both actions appear in the inspector panel for a selected project and require a JIT-capable build (they are unavailable in JIT-less builds):

- **AOT Run** (AOT コンパイル実行) precompiles the project to a temporary AOT object and plays it through the AOT path, then returns to the launcher. This is the graphical equivalent of `xyo aot --obj` followed by `xyo play --aot`.
- **AOT Export** (単体実行ファイルを書き出し) writes a standalone executable next to the project, named after the project file, or `<name>-aot` when that name is already taken. The exported file plays the project by itself (`./app`) or headlessly (`./app run`). Progress is shown in a progress bar, and the status line reports the script and slot counts on success.

A project that cannot be AOT-compiled reports why in the status line instead of failing silently; run it normally (`xyo play`) in that case.

## Verify the launcher automatically

The launcher has a scripted verification mode driven by environment variables, used for layout and behavior regression tests. It runs without any interaction and exits on its own:

| Variable | Effect |
| --- | --- |
| `XYO_GUI_ACTIONS` | Comma-separated action list, executed in order, one step at a time. Because a non-empty list is set, the launcher runs one-shot: it processes the queue and exits instead of reopening. |
| `XYO_GUI_SHOT=path.ppm` | Save the launcher window (PPM image) when it exits — for layout regression checks. |
| `XYO_GUI_EXIT_FRAMES=N` | Exit after roughly `N` frames of UI time (≈30 ms per frame) even without actions. AOT builds pause the counter while they run. |
| `XYO_GUI_DEBUG=1` | Log the selection, export, and the resulting run options (scale, fps, turbo, JIT/lazy mode, GPU, danger) to stderr. |

Available actions include navigation (`down`, `up`, `home`, `end`, `back`, `backnav`, `forward`, `browse-home`, `examples`, `sort`, `settings`, `view-list`, `view-icons`, `dark`, `recent0`, `wheeldown`, `wheelup`), activation (`enter`/`run`, `aotrun`, `export`), options (`scale:N`, `fps:N`, `jit:hotspot|eager|off`, `lazy:auto|on|off`, `gpu:off|ray|path`, `turbo:0|1`, `danger:0|1`), and direct manipulation (`search:TEXT`, `path:PATH`, `click:X:Y`, `resize:WxH`, `quit`).

For example, select the first project, export its AOT executable, and capture the window:

```sh
XYO_GUI_ACTIONS="home,export" \
XYO_GUI_SHOT=launcher.ppm \
XYO_GUI_DEBUG=1 \
xyo gui path/to/projects
```

Or simply screenshot the launcher as-is and quit:

```sh
XYO_GUI_EXIT_FRAMES=10 XYO_GUI_SHOT=launcher.ppm xyo gui
```
