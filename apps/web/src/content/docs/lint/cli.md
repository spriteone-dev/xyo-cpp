---
title: CLI Reference
description: Commands, flags, input discovery, output formats, and exit codes for the xyo-lint command-line tool.
---

`xyo-lint` is built at `packages/linter/build/xyo-lint` by default.

## Synopsis

```text
xyo-lint [options] <path...>              Check projects (same as 'check')
xyo-lint check [options] <path...>        Find bugs, smells, and perfumes
xyo-lint stats [options] <path...>        Extract project metrics
xyo-lint metrics [options] <path...>      Alias for 'stats'
xyo-lint list [group]                     List available finders or metrics
xyo-lint -h | --help                      Show help
xyo-lint -v | --version                   Show version
```

- With no subcommand, the first positional argument is treated as an input path for an implicit `check`.
- `stats` and `metrics` are equivalent.
- `list` takes at most one group argument and does not require input paths.

## Commands

### `check` (default)

Finds bugs, smells, and perfumes in each input project.

```sh
./xyo-lint check project.sb3
./xyo-lint --detectors bugs,smells --format json -o report.json project.sb3
./xyo-lint check -d endless_recursion,message_never_sent -f csv projects/
./xyo-lint check -d "bugs,smells,perfumes" --ignore-loose-blocks project.sb3
```

### `stats` / `metrics`

Extracts metrics for each input project.

```sh
./xyo-lint stats --metrics all --format csv project.sb3
./xyo-lint metrics -m block_count,statement_count,halstead_volume project.sb3
```

### `list`

Prints registered finder or metric names. Valid groups are `all` (default), `bugs`, `smells`, `perfumes`, and `metrics`.

```sh
./xyo-lint list            # same as 'list all'
./xyo-lint list all
./xyo-lint list bugs
./xyo-lint list smells
./xyo-lint list perfumes
./xyo-lint list metrics
```

`list all` prints section headers with counts (`Bugs (47):`, `Smells (44):`, `Perfumes (29):`, `Metrics (63):`) followed by indented names. The category and `metrics` forms print one name per line with no header.

### `-h` / `--help` and `-v` / `--version`

Print usage or `xyo-lint 0.1.0` to stdout and exit `0`.

## Input paths

Input paths may be:

- `.sb3` archives containing `project.json`;
- raw `project.json` files (or any JSON file containing a Scratch `targets` array);
- directories, searched recursively for `.sb3` and `.json` files (case-insensitive extensions).

Multiple input paths can be given. Discovered files within each directory are processed in sorted order, and duplicate paths are de-duplicated using canonical paths. `Program::name` is set to the input basename.

## Options

| Option | Default | Description |
| --- | --- | --- |
| `-d`, `--detectors <list>` | `all` | Finders to run for `check`. Accepts `all`, `default` (bugs + smells), `bugs`, `smells`, `perfumes`, or a comma-separated list of finder names. |
| `-m`, `--metrics <list>` | `all` | Metrics to extract for `stats`/`metrics`. Accepts `all` or a comma-separated list of metric names. |
| `-f`, `--format <format>` | `console` | Output format: `console`, `json`, or `csv`. |
| `-o`, `--output <file>` | stdout | Write output to `<file>`; `-` also means stdout. |
| `--ignore-loose-blocks` | off | Ignore loose/unattached blocks during analysis. |
| `-h`, `--help` | — | Print usage and exit 0. |
| `-v`, `--version` | — | Print the version and exit 0. |

Both `--option value` and `--option=value` forms are accepted. Short options accept attached values (`-dall`, `-fjson`). `--` ends option parsing.

Detector and metric names are trimmed and may be comma- or whitespace-separated. Detector tokens combine as a union: a finder runs if selected by any group or name. `default` means bugs + smells (perfumes are excluded); `all` includes perfumes. Unknown finder or metric names are rejected by the CLI with exit status `1` (the C++ API ignores unknown names and returns only matches); unknown formats and list groups are also rejected.

## Output formats

Each formatter is also available through the C++ API (`formatIssuesConsole`, `formatIssuesJson`, `formatIssuesCsv`, and the corresponding metric formatters).

### Issues — console

```text
Project: project.sb3
Issues: 2 (bugs=1, smells=1, perfumes=0)
  [BUG] comparing_literals (Sprite1:abc123) - comparing_literals
  [SMELL] unused_variables (Sprite1) - unused_variables
```

A project with an empty name is printed as `<unnamed>`.

### Issues — JSON

```json
{
  "project": "project.sb3",
  "summary": {"total": 1, "bugs": 1, "smells": 0, "perfumes": 0},
  "issues": [
    {"finder": "comparing_literals", "type": "BUG", "severity": "MEDIUM",
     "sprite": "Sprite1", "script": "hat_id", "block": "abc123", "hint": "comparing_literals"}
  ]
}
```

Each issue has `finder`, `type` (`BUG`/`SMELL`/`PERFUME`), `severity` (`LOW`/`MEDIUM`/`HIGH`), `sprite`, `script`, `block`, and `hint`. The `hint` field is LitterBox's canonical hint key, not translated prose.

### Issues — CSV

Header:

```text
project,finder,type,severity,sprite,script,block,hint
```

Fields containing commas, quotes, or newlines are RFC-4180 quoted with doubled quotes.

### Metrics — console

```text
Project: project.sb3
  block_count: 42
  hat_count: 3
```

Metric values use 6 significant digits in console output.

### Metrics — JSON

```json
{
  "project": "project.sb3",
  "metrics": {
    "block_count": 42,
    "hat_count": 3
  }
}
```

### Metrics — CSV

Header `project,<selected metric names...>` followed by one row with the project name and values.

JSON and CSV metric values use up to 10 significant digits.

### Batch output

When multiple inputs are processed in one invocation:

- **console**: documents are separated by a blank line;
- **JSON**: documents are wrapped in a top-level JSON array so the output remains valid JSON;
- **CSV**: the first header row is kept and subsequent data rows are concatenated.

## Exit codes and errors

| Situation | Exit code |
| --- | --- |
| Analysis succeeds (`check` with or without findings, `stats`, `list`, help/version) | `0` |
| Unknown option, command usage error, missing value, invalid format/list group, unknown detector/metric name, missing input path | `1` |
| Unreadable/missing input path, failed output write, malformed/unloadable project | `1` |

With multiple inputs, a failed input logs `xyo-lint: <path>: <message>` to stderr and marks exit status `1`, while remaining inputs are still processed. If no project files are discovered, xyo-lint reports `no .sb3 or .json files found`; it exits `1` if an error also occurred, otherwise `0`. `-o <file>` writes in binary/truncate mode; `-o -` or omitting `-o` writes stdout.
