---
title: xyo minify
description: Losslessly shrink a Scratch .sb3 file by compressing assets, shortening IDs, and removing unreachable data.
---

`xyo minify` shrinks a `.sb3` project losslessly by deflate-compressing archive entries (`.json`, `.svg`, `.wav`, `.ttf`, `.otf`), shortening block and comment IDs, and dropping unreferenced assets and unreachable blocks.

```text
xyo minify <in.sb3> [-o out.sb3] [--aggressive] [--strip-comments]
           [--keep-ids] [--keep-assets] [--keep-orphans]
           [--level N] [--store]
```

Without `-o`, the output is written to `<in>.min.sb3` (inserting `.min` before `.sb3`).

## Options

| Option | Effect |
| --- | --- |
| `-o out.sb3` | Output file path (default `<in>.min.sb3`). |
| `--level N` | ZIP compression level `0`–`9` (default `9`; clamped to range). |
| `--store` | Store entries uncompressed (level `0`); other minify steps still run. |
| `--keep-ids` | Preserve original block and comment IDs. |
| `--keep-assets` | Keep assets that nothing references. |
| `--keep-orphans` | Keep unreachable blocks. |
| `--strip-comments` | Remove all project comments. |
| `--aggressive` | Also remove variables, lists, and broadcasts that nothing uses. |

> Apply `--strip-comments` and `--aggressive` only to a copy: removed comments and unused definitions cannot be recovered from the output.

## Examples

```sh
# Lossless minify
xyo minify project.sb3

# Maximum shrinkage including unused variables and comments
xyo minify project.sb3 -o project.min.sb3 --aggressive --strip-comments
```
