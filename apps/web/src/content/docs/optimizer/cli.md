---
title: CLI reference
description: Choose what xyo minify preserves and when to use xyo optimize.
---

## minify

```sh
./xyo minify project.sb3 -o compact.sb3 --keep-ids --keep-assets
```

Use this combination when another tool refers to block IDs or stores extra files in the archive.

| Option | Effect |
| --- | --- |
| `-o FILE`, `--output FILE` | Write the result to this path. |
| `--keep-ids` | Preserve block and comment IDs. |
| `--keep-assets` | Keep unreferenced assets in the archive. |
| `--keep-orphans` | Keep unreachable blocks and their attached comments. |
| `--level N` | Set ZIP compression from 0 to 9. The default is 9. |
| `--store` | Disable ZIP compression. Other minification steps still run. |
| `--strip-comments` | Remove all project comments. |
| `--aggressive` | Remove variables, lists, and broadcasts identified as unused. |

The last two options can remove material you still want in the editor. Apply them only to a separate copy.

## optimize

```sh
./xyo optimize project.sb3 -o optimized.sb3 --report
```

This command can fold constant expressions, inline procedures, and unroll loops. It also runs minification by default. Use `--no-minify` to examine the script changes separately or `--no-unroll` to avoid duplicating loop bodies.

Compare behavior and runtime with the original under the same inputs. A smaller archive alone does not tell you whether the scripts run faster.
