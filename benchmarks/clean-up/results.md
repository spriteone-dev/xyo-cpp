# Clean up Blocks Benchmark (`xyo-fmt` vs TurboWarp vs Scratch)

- **Date**: 2026-12-19T15:41:57.089Z
- **OS**: linux 7.3.8 (x64)
- **CPU**: AMD Ryzen AI 7 PRO 350 w/ Radeon 860M (16 cores)
- **Node**: v26.14.0
- **Browser**: Google Chrome 158.0.8127.107 (headless)
- **Upstream refs**: TurboWarp/scratch-gui `3f6dae284e`, scratchfoundation/scratch-blocks `36be1c7fc0`
- **Runs per workload**: 7 (median reported)

## Headless (CLI / Node.js)

| Workload | Scripts | Blocks | `xyo-fmt` (json) | `xyo-fmt` (sb3) | TurboWarp Clean up+ (Node) | Scratch `cleanUp` (Node) | `xyo-fmt` vs TurboWarp | `xyo-fmt` vs Scratch |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `small` | 10 | 60 | 1.77 ms | 2.10 ms | 0.107 ms | 0.065 ms | **0.06x** | **0.04x** |
| `medium` | 80 | 488 | 2.77 ms | 4.77 ms | 1.15 ms | 0.865 ms | **0.41x** | **0.31x** |
| `large` | 300 | 2111 | 3.85 ms | 5.91 ms | 3.13 ms | 3.43 ms | **0.81x** | **0.89x** |
| `xlarge` | 1000 | 6920 | 7.42 ms | 14.26 ms | 12.62 ms | 11.75 ms | **1.70x** | **1.58x** |

## Browser (Chrome SVG DOM `getBBox` + `transform`)

| Workload | Scripts | Blocks | `xyo-fmt` (json, ref) | TurboWarp Clean up+ (Chrome) | Scratch `cleanUp` (Chrome) | `xyo-fmt` vs TurboWarp (Browser) | `xyo-fmt` vs Scratch (Browser) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `small` | 10 | 60 | 1.77 ms | 0.100 ms | 0.100 ms | **0.06x** | **0.06x** |
| `medium` | 80 | 488 | 2.77 ms | 0.700 ms | 0.800 ms | **0.25x** | **0.29x** |
| `large` | 300 | 2111 | 3.85 ms | 5.20 ms | 5.10 ms | **1.35x** | **1.33x** |
| `xlarge` | 1000 | 6920 | 7.42 ms | 38.70 ms | 40.90 ms | **5.21x** | **5.51x** |

## Notes

- `xyo-fmt` (json/sb3) times include full process spawn + file I/O + formatting + output write.
- Headless TurboWarp/Scratch times measure `JSON.parse` + upstream layout algorithm + `JSON.stringify` in Node.js (no DOM).
- Browser TurboWarp/Scratch times measure the layout algorithm running in Chrome against real SVG `<g>`/`<rect>` elements (`getBBox()` + `transform` updates).
