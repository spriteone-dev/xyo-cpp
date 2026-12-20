# Scratch Linter Benchmark (`xyo-lint` vs LitterBox)

- **Date**: 2026-12-20T06:12:07.899Z
- **OS**: linux 7.3.8 (x64)
- **CPU**: AMD Ryzen AI 7 PRO 350 w/ Radeon 860M (16 cores)
- **Node**: v26.14.0
- **`xyo-lint`**: `xyo-lint 0.1.0`
- **Upstream ref**: se2p/LitterBox `42664b797d`
- **Runs per workload**: 3 warm iterations (median/P95 reported; cold is the first timed invocation)
- **LitterBox**: available (`Litterbox-1.12.full.jar`)

## Fixtures

| Workload | Kind | Format | Files | Targets | Scripts | Blocks | JSON bytes | SB3 bytes |
|---|---|---|---:|---:|---:|---:|---:|---:|
| `small` | synthetic | sb3 | 1 | 2 | 7 | 50 | 8565 | 1543 |
| `medium` | synthetic | sb3 | 1 | 2 | 58 | 500 | 76367 | 7264 |
| `large` | synthetic | sb3 | 1 | 2 | 612 | 5000 | 767068 | 62008 |
| `real-fixtures` | real | json | 53 | 105 | 145 | 767 | 651895 | N/A |

## `xyo-lint` Standalone Latency & Throughput

| Workload | Command | Blocks | Cold | Warm median | P95 | Ops/sec | Blocks/sec |
|---|---|---:|---:|---:|---:|---:|---:|
| `small` | `check --detectors all` | 50 | 4.18 ms | 3.88 ms | 3.99 ms | 258/s | 12.88k/s |
| `small` | `stats --metrics all` | 50 | 2.58 ms | 4.28 ms | 5.00 ms | 234/s | 11.70k/s |
| `medium` | `check --detectors all` | 500 | 14.03 ms | 14.58 ms | 19.68 ms | 68.6/s | 34.30k/s |
| `medium` | `stats --metrics all` | 500 | 14.31 ms | 15.58 ms | 15.69 ms | 64.2/s | 32.09k/s |
| `large` | `check --detectors all` | 5000 | 435.7 ms | 414.2 ms | 428.5 ms | 2.41/s | 12.07k/s |
| `large` | `stats --metrics all` | 5000 | 118.6 ms | 127.1 ms | 180.5 ms | 7.87/s | 39.35k/s |
| `real-fixtures` | `check --detectors all` | 767 | 27.23 ms | 22.82 ms | 23.75 ms | 43.8/s | 33.61k/s |
| `real-fixtures` | `stats --metrics all` | 767 | 25.52 ms | 23.13 ms | 24.09 ms | 43.2/s | 33.16k/s |

## Upstream LitterBox Comparison

| Workload | Blocks | `xyo-lint` check | LitterBox check | `xyo-lint` vs LitterBox (check) | `xyo-lint` stats | LitterBox stats | `xyo-lint` vs LitterBox (stats) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `small` | 50 | 3.88 ms | 1012.0 ms | **260.7x** | 4.28 ms | 947.5 ms | **221.6x** |
| `medium` | 500 | 14.58 ms | 1358.7 ms | **93.2x** | 15.58 ms | 1514.8 ms | **97.2x** |
| `large` | 5000 | 414.2 ms | N/A | - | 127.1 ms | N/A | - |
| `real-fixtures` | 767 | 22.82 ms | 1794.5 ms | **78.6x** | 23.13 ms | 1587.0 ms | **68.6x** |

LitterBox invocation errors:

- `large` check: spawnSync java ETIMEDOUT
- `large` stats: spawnSync java ETIMEDOUT

## Notes

- `xyo-lint` timings include full process spawn + file/ZIP I/O + parsing + all selected checks/metrics + stdout output (discarded).
- `Cold` is the first timed invocation for that command/workload; `Warm median`/`P95` are measured after one discarded warmup.
- `Ops/sec = 1000 / warm median ms`; `Blocks/sec = total blocks * 1000 / warm median ms` (for `real-fixtures`, blocks are summed across all JSON files in the directory).
- Synthetic workloads are deterministic Scratch 3.0 projects generated at 50 / 500 / 5000 blocks and benchmarked as `.sb3`; `real-fixtures` benchmarks the top-level `.json` fixtures from the LitterBox test suite in a single directory invocation.
- LitterBox runs invoke a fresh JVM per measurement on the same fixture path and include JVM startup; speedup is `LitterBox median / xyo-lint median` (>1x means `xyo-lint` is faster).
