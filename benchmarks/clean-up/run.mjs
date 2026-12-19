#!/usr/bin/env node
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { performance } from "node:perf_hooks";
import { fileURLToPath } from "node:url";

import { withBrowserPage } from "../_shared/browser.mjs";
import { BENCHMARKS_ROOT, REPO_ROOT, ensureRepo } from "../_shared/repos.mjs";
import { formatMs, formatSpeedup, getEnvInfo, summarize } from "../_shared/stats.mjs";
import {
  buildBrowserHarnessScript,
  runScratchCleanUpHeadless,
  runTurboWarpCleanUpHeadless,
  verifyUpstreamSources,
} from "./algorithms.mjs";
import { writeWorkloads } from "./generate-fixtures.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));

function parseArgs(argv) {
  const opts = {
    mode: "both", // headless | browser | both
    headed: false,
    runs: 7,
    updateRepos: false,
    outDir: __dirname,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--mode" && argv[i + 1]) opts.mode = argv[++i];
    else if (a === "--headed") opts.headed = true;
    else if (a === "--runs" && argv[i + 1]) opts.runs = Math.max(1, Number(argv[++i]));
    else if (a === "--update-repos") opts.updateRepos = true;
    else if (a === "--out-dir" && argv[i + 1]) opts.outDir = path.resolve(argv[++i]);
    else if (a === "-h" || a === "--help") {
      console.log(`Usage: node benchmarks/clean-up/run.mjs [options]
  --mode <both|headless|browser>  Benchmark mode (default: both)
  --headed                        Run browser benchmark in a visible window
  --runs <N>                      Measured iterations per workload (default: 7)
  --update-repos                  Pull latest commits in shared benchmarks/.repos
  --out-dir <dir>                 Output directory for results.json / results.md`);
      process.exit(0);
    }
  }
  return opts;
}

function findXyoFmtBinary() {
  const candidates = [
    process.env.XYO_FMT_BIN,
    path.join(REPO_ROOT, "packages/formatter/build/xyo-fmt"),
    path.join(REPO_ROOT, "packages/formatter/build/Release/xyo-fmt"),
  ].filter(Boolean);
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  throw new Error(
    `xyo-fmt binary not found. Build it first:\n  cmake -S packages/formatter -B packages/formatter/build -DCMAKE_BUILD_TYPE=Release && cmake --build packages/formatter/build -j`,
  );
}

function benchSync(runs, fn) {
  // 1 warmup run
  fn();
  const samples = [];
  for (let i = 0; i < runs; i++) {
    const t0 = performance.now();
    fn();
    samples.push(performance.now() - t0);
  }
  return summarize(samples);
}

function extractBrowserItems(jsonText) {
  const project = JSON.parse(jsonText);
  const sprite = project.targets.find((t) => !t.isStage) || project.targets[0];
  const blocks = sprite.blocks || {};
  const items = [];
  for (const [id, b] of Object.entries(blocks)) {
    if (!b || !b.topLevel) continue;
    let count = 0;
    let cur = id;
    const seen = new Set();
    while (cur && blocks[cur] && !seen.has(cur)) {
      seen.add(cur);
      count++;
      cur = blocks[cur].next;
    }
    const isHat =
      b.opcode.startsWith("event_when") ||
      b.opcode === "control_start_as_clone" ||
      b.opcode === "procedures_definition";
    items.push({
      id,
      isHat,
      x: b.x || 0,
      y: b.y || 0,
      width: 180 + ((count * 17) % 120),
      height: (isHat ? 64 : 48) + Math.max(0, count - 1) * 48,
    });
  }
  return items;
}

function renderMarkdown(report) {
  const lines = [];
  lines.push("# Clean up Blocks Benchmark (`xyo-fmt` vs TurboWarp vs Scratch)");
  lines.push("");
  lines.push(`- **Date**: ${report.env.timestamp}`);
  lines.push(`- **OS**: ${report.env.os}`);
  lines.push(`- **CPU**: ${report.env.cpu} (${report.env.cores} cores)`);
  lines.push(`- **Node**: ${report.env.node}`);
  if (report.browser?.version) {
    lines.push(`- **Browser**: ${report.browser.version} (${report.browser.headless ? "headless" : "headed"})`);
  }
  lines.push(
    `- **Upstream refs**: ` +
      `TurboWarp/scratch-gui \`${report.repos["turbowarp-gui"].shortSha}\`, ` +
      `scratchfoundation/scratch-blocks \`${report.repos["scratch-blocks"].shortSha}\``,
  );
  lines.push(`- **Runs per workload**: ${report.runs} (median reported)`);
  lines.push("");

  if (report.headless) {
    lines.push("## Headless (CLI / Node.js)");
    lines.push("");
    lines.push(
      "| Workload | Scripts | Blocks | `xyo-fmt` (json) | `xyo-fmt` (sb3) | TurboWarp Clean up+ (Node) | Scratch `cleanUp` (Node) | `xyo-fmt` vs TurboWarp | `xyo-fmt` vs Scratch |",
    );
    lines.push("|---|---:|---:|---:|---:|---:|---:|---:|---:|");
    for (const w of report.workloads) {
      const h = report.headless[w.name];
      lines.push(
        `| \`${w.name}\` | ${w.scripts} | ${w.blockCount} | ${formatMs(h.xyoFmtJson.medianMs)} | ${formatMs(h.xyoFmtSb3.medianMs)} | ${formatMs(h.turbowarpNode.medianMs)} | ${formatMs(h.scratchNode.medianMs)} | ${formatSpeedup(h.turbowarpNode.medianMs, h.xyoFmtJson.medianMs)} | ${formatSpeedup(h.scratchNode.medianMs, h.xyoFmtJson.medianMs)} |`,
      );
    }
    lines.push("");
  }

  if (report.browser) {
    lines.push("## Browser (Chrome SVG DOM `getBBox` + `transform`)");
    lines.push("");
    lines.push(
      "| Workload | Scripts | Blocks | `xyo-fmt` (json, ref) | TurboWarp Clean up+ (Chrome) | Scratch `cleanUp` (Chrome) | `xyo-fmt` vs TurboWarp (Browser) | `xyo-fmt` vs Scratch (Browser) |",
    );
    lines.push("|---|---:|---:|---:|---:|---:|---:|---:|");
    for (const w of report.workloads) {
      const b = report.browser.results[w.name];
      const xyoMs = report.headless?.[w.name]?.xyoFmtJson?.medianMs ?? null;
      lines.push(
        `| \`${w.name}\` | ${w.scripts} | ${w.blockCount} | ${formatMs(xyoMs)} | ${formatMs(b.turbowarpBrowser.medianMs)} | ${formatMs(b.scratchBrowser.medianMs)} | ${formatSpeedup(b.turbowarpBrowser.medianMs, xyoMs)} | ${formatSpeedup(b.scratchBrowser.medianMs, xyoMs)} |`,
      );
    }
    lines.push("");
  }

  lines.push("## Notes");
  lines.push("");
  lines.push(
    "- `xyo-fmt` (json/sb3) times include full process spawn + file I/O + formatting + output write.",
  );
  lines.push(
    "- Headless TurboWarp/Scratch times measure `JSON.parse` + upstream layout algorithm + `JSON.stringify` in Node.js (no DOM).",
  );
  lines.push(
    "- Browser TurboWarp/Scratch times measure the layout algorithm running in Chrome against real SVG `<g>`/`<rect>` elements (`getBBox()` + `transform` updates).",
  );
  lines.push("");
  return lines.join("\n");
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  const xyoFmtBin = findXyoFmtBinary();

  // 1. Ensure shared upstream repos are present
  const twRepo = ensureRepo("turbowarp-gui", { update: opts.updateRepos });
  const sbRepo = ensureRepo("scratch-blocks", { update: opts.updateRepos });
  verifyUpstreamSources(twRepo.dir, sbRepo.dir);

  // 2. Generate deterministic fixtures
  const workDir = path.join(BENCHMARKS_ROOT, ".work", "clean-up");
  const workloads = writeWorkloads(workDir);

  const report = {
    benchmark: "clean-up",
    mode: opts.mode,
    runs: opts.runs,
    env: getEnvInfo(),
    repos: {
      "turbowarp-gui": { url: twRepo.url, sha: twRepo.sha, shortSha: twRepo.shortSha, date: twRepo.date },
      "scratch-blocks": { url: sbRepo.url, sha: sbRepo.sha, shortSha: sbRepo.shortSha, date: sbRepo.date },
    },
    workloads: workloads.map(({ name, scripts, blockCount, comments, jsonBytes, sb3Bytes }) => ({
      name,
      scripts,
      blockCount,
      comments,
      jsonBytes,
      sb3Bytes,
    })),
    headless: null,
    browser: null,
  };

  // 3. Headless benchmarks
  if (opts.mode === "both" || opts.mode === "headless") {
    report.headless = {};
    for (const w of workloads) {
      console.error(`[headless] ${w.name} (${w.scripts} scripts, ${w.blockCount} blocks)...`);
      const jsonText = fs.readFileSync(w.jsonPath, "utf8");
      const outJson = path.join(workDir, `${w.name}.fmt.json`);
      const outSb3 = path.join(workDir, `${w.name}.fmt.sb3`);

      const xyoFmtJson = benchSync(opts.runs, () => {
        execFileSync(xyoFmtBin, ["--json", "-q", w.jsonPath, "-o", outJson], { stdio: "ignore" });
      });
      const xyoFmtSb3 = benchSync(opts.runs, () => {
        execFileSync(xyoFmtBin, ["-q", w.sb3Path, "-o", outSb3], { stdio: "ignore" });
      });
      const turbowarpNode = benchSync(opts.runs, () => {
        runTurboWarpCleanUpHeadless(jsonText);
      });
      const scratchNode = benchSync(opts.runs, () => {
        runScratchCleanUpHeadless(jsonText);
      });

      report.headless[w.name] = { xyoFmtJson, xyoFmtSb3, turbowarpNode, scratchNode };
    }
  }

  // 4. Browser benchmarks (real Chrome SVG DOM)
  if (opts.mode === "both" || opts.mode === "browser") {
    console.error(`[browser] launching Chrome (${opts.headed ? "headed" : "headless"})...`);
    const browserWorkloads = workloads.map((w) => ({
      name: w.name,
      runs: opts.runs + 1, // +1 warmup
      items: extractBrowserItems(fs.readFileSync(w.jsonPath, "utf8")),
    }));

    const { results: rawBrowser, meta } = await withBrowserPage(
      { headless: !opts.headed },
      async (cdp, metaInfo) => {
        const script = buildBrowserHarnessScript(browserWorkloads);
        const results = await cdp.evaluate(script);
        return { results, meta: metaInfo };
      },
    );

    const browserResults = {};
    for (const w of workloads) {
      const r = rawBrowser[w.name];
      // Drop first warmup sample
      browserResults[w.name] = {
        turbowarpBrowser: summarize(r.twSamples.slice(1)),
        scratchBrowser: summarize(r.scratchSamples.slice(1)),
      };
    }
    report.browser = {
      version: meta.version,
      headless: meta.headless,
      results: browserResults,
    };
  }

  // 5. Write JSON & Markdown outputs
  fs.mkdirSync(opts.outDir, { recursive: true });
  const jsonOutPath = path.join(opts.outDir, "results.json");
  const mdOutPath = path.join(opts.outDir, "results.md");
  fs.writeFileSync(jsonOutPath, JSON.stringify(report, null, 2) + "\n", "utf8");
  const md = renderMarkdown(report);
  fs.writeFileSync(mdOutPath, md, "utf8");

  console.error(`[done] wrote ${jsonOutPath}`);
  console.error(`[done] wrote ${mdOutPath}`);
  console.log(md);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
