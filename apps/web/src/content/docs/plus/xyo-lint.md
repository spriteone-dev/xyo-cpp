---
title: xyo lint
description: Run the xyo-lint static checker on .sb3 and project.json files to find bugs, smells, perfumes, and metrics.
---

`xyo lint` runs [xyo-lint](/lint/) without executing the project. It checks `.sb3` archives and raw `project.json` files, reports performance and code-quality findings, and can extract project metrics as console text, JSON, or CSV.

```text
xyo lint [options] <path...>              Check projects (same as 'check')
xyo lint check [options] <path...>        Find bugs, smells, and perfumes
xyo lint stats [options] <path...>        Extract project metrics
xyo lint metrics [options] <path...>      Alias for 'stats'
xyo lint list [group]                     List available finders or metrics
xyo lint -h | --help                      Show this help
xyo lint -v | --version                   Show version
```

Inputs may be `.sb3` files, `.json` project files, or directories, which are searched recursively for both extensions. Multiple inputs are processed in sorted order and duplicate paths are ignored.

## Commands

- `xyo lint <path...>` — implicit `check`; finds bugs, smells, and perfumes.
- `xyo lint check [options] <path...>` — explicit checker invocation.
- `xyo lint stats [options] <path...>` — extracts project metrics; `metrics` is an alias.
- `xyo lint list [group]` — prints available finder or metric names. Groups are `all` (default), `bugs`, `smells`, `perfumes`, and `metrics`.

## Options

| Option | Default | Effect |
| --- | --- | --- |
| `-d`, `--detectors <list>` | `all` | Finders for `check`: `all`, `default`, `bugs`, `smells`, `perfumes`, or a comma-separated list of finder names. |
| `-m`, `--metrics <list>` | `all` | Metrics for `stats`/`metrics`: `all` or a comma-separated list of metric names. |
| `-f`, `--format <format>` | `console` | Output format: `console`, `json`, or `csv`. |
| `-o`, `--output <file>` | stdout | Write output to a file; `-` also means stdout. |
| `--ignore-loose-blocks` | off | Ignore unattached loose blocks while checking. |
| `-h`, `--help` | — | Print help and exit `0`. |
| `-v`, `--version` | — | Print version and exit `0`. |

Both `--option value` and `--option=value` forms are accepted, along with attached short-option values such as `-dall` or `-fjson`. `--` ends option parsing.

## Examples

```sh
# Check a project with the default finder groups
xyo lint game.sb3

# Check only bugs and smells, ignoring loose blocks
xyo lint check -d bugs,smells --ignore-loose-blocks game.sb3

# Produce a JSON report for every project under a directory
xyo lint check -f json -o report.json projects/

# Extract selected metrics as CSV
xyo lint stats -m block_count,hat_count -f csv game.sb3

# List available finders and metrics
xyo lint list all
```

When several files are processed, console output separates documents with blank lines, CSV keeps a single header, and JSON wraps documents in a top-level array. Exit status is `0` on successful analysis, and `1` for invalid usage, unknown detector/metric names, or unreadable inputs.
