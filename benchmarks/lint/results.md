# Scratch Linter Benchmark (`xyo-lint` vs LitterBox)

- **Date**: 2026-12-20T04:49:44.297Z
- **OS**: linux 7.3.8 (x64)
- **CPU**: AMD Ryzen AI 7 PRO 350 w/ Radeon 860M (16 cores)
- **Node**: v26.14.0
- **`xyo-lint`**: `xyo-lint 0.1.0`
- **Upstream ref**: se2p/LitterBox `42664b797d`
- **Runs per workload**: 5 warm iterations (median/P95 reported; cold is the first timed invocation)
- **LitterBox**: not run — LitterBox jar is not built yet and Maven is not installed (build with JDK 21+: mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package, or provide LITTERBOX_JAR)

## Fixtures

| Workload | Kind | Format | Files | Targets | Scripts | Blocks | JSON bytes | SB3 bytes |
|---|---|---|---:|---:|---:|---:|---:|---:|
| `small` | synthetic | sb3 | 1 | 2 | 7 | 50 | 8565 | 1543 |
| `medium` | synthetic | sb3 | 1 | 2 | 58 | 500 | 76367 | 7264 |
| `large` | synthetic | sb3 | 1 | 2 | 612 | 5000 | 767068 | 62008 |
| `real-fixtures` | real | json | 54 | 177 | 725 | 10997 | 4777840 | N/A |

## `xyo-lint` Standalone Latency & Throughput

| Workload | Command | Blocks | Cold | Warm median | P95 | Ops/sec | Blocks/sec |
|---|---|---:|---:|---:|---:|---:|---:|
| `small` | `check --detectors all` | 50 | 4.94 ms | 3.59 ms | 4.96 ms | 278/s | 13.92k/s |
| `small` | `stats --metrics all` | 50 | 4.09 ms | 3.95 ms | 4.78 ms | 253/s | 12.67k/s |
| `medium` | `check --detectors all` | 500 | 17.71 ms | 18.41 ms | 19.12 ms | 54.3/s | 27.16k/s |
| `medium` | `stats --metrics all` | 500 | 15.73 ms | 15.55 ms | 20.44 ms | 64.3/s | 32.14k/s |
| `large` | `check --detectors all` | 5000 | 396.6 ms | 356.9 ms | 363.3 ms | 2.80/s | 14.01k/s |
| `large` | `stats --metrics all` | 5000 | 101.1 ms | 100.1 ms | 100.7 ms | 9.99/s | 49.94k/s |
| `real-fixtures` | `check --detectors all` | 10997 | 393.7 ms | 421.6 ms | 544.9 ms | 2.37/s | 26.08k/s |
| `real-fixtures` | `stats --metrics all` | 10997 | 418.6 ms | 414.8 ms | 457.9 ms | 2.41/s | 26.51k/s |

## Upstream LitterBox Comparison

LitterBox comparison was skipped.

- **Reason**: LitterBox jar is not built yet and Maven is not installed (build with JDK 21+: mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package, or provide LITTERBOX_JAR)
- **How to enable**: Build the LitterBox fat jar with `mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package` (requires Maven and JDK 21+), or pass `--litterbox-jar <path>` / set `LITTERBOX_JAR`.
- **Java**: openjdk version "17.0.21.1" 2026-11-17

## Notes

- `xyo-lint` timings include full process spawn + file/ZIP I/O + parsing + all selected checks/metrics + stdout output (discarded).
- `Cold` is the first timed invocation for that command/workload; `Warm median`/`P95` are measured after one discarded warmup.
- `Ops/sec = 1000 / warm median ms`; `Blocks/sec = total blocks * 1000 / warm median ms` (for `real-fixtures`, blocks are summed across all JSON files in the directory).
- Synthetic workloads are deterministic Scratch 3.0 projects generated at 50 / 500 / 5000 blocks and benchmarked as `.sb3`; `real-fixtures` benchmarks the top-level `.json` fixtures from the LitterBox test suite in a single directory invocation.
- LitterBox runs invoke a fresh JVM per measurement on the same fixture path and include JVM startup; speedup is `LitterBox median / xyo-lint median` (>1x means `xyo-lint` is faster).
