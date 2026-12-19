#!/usr/bin/env node
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { performance } from "node:perf_hooks";
import { fileURLToPath, pathToFileURL } from "node:url";

import { withBrowserPage } from "../_shared/browser.mjs";
import { BENCHMARKS_ROOT, REPO_ROOT, ensureRepo } from "../_shared/repos.mjs";
import { formatMs, formatSpeedup, getEnvInfo, summarize } from "../_shared/stats.mjs";
import { writeWorkloads } from "./generate-fixtures.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const RENDER_PKG_DIR = path.join(REPO_ROOT, "packages/render");
const RENDER_DIST_DIR = path.join(RENDER_PKG_DIR, "dist");

function parseArgs(argv) {
  const opts = {
    mode: "both", // headless | browser | both
    headed: false,
    runs: 7,
    style: "scratch3",
    updateRepos: false,
    outDir: __dirname,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--mode" && argv[i + 1]) opts.mode = argv[++i];
    else if (a === "--headed") opts.headed = true;
    else if (a === "--runs" && argv[i + 1]) opts.runs = Math.max(1, Number(argv[++i]));
    else if (a === "--style" && argv[i + 1]) opts.style = argv[++i];
    else if (a === "--update-repos") opts.updateRepos = true;
    else if (a === "--out-dir" && argv[i + 1]) opts.outDir = path.resolve(argv[++i]);
    else if (a === "-h" || a === "--help") {
      console.log(`Usage: node benchmarks/blocks/run.mjs [options]
  --mode <both|headless|browser>  Benchmark mode (default: both)
  --headed                        Run browser benchmark in a visible window
  --runs <N>                      Measured iterations per workload (default: 7)
  --style <scratch3|scratch2>     Render style (default: scratch3)
  --update-repos                  Pull latest commits in shared benchmarks/.repos
  --out-dir <dir>                 Output directory for results.json / results.md`);
      process.exit(0);
    }
  }
  return opts;
}

function findXyoRenderBinary() {
  const candidates = [
    process.env.XYO_RENDER_BIN,
    path.join(RENDER_PKG_DIR, "build/xyo-render"),
    path.join(RENDER_PKG_DIR, "build/Release/xyo-render"),
  ].filter(Boolean);
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  throw new Error(
    `xyo-render binary not found. Build it first:\n  cmake -S packages/render -B packages/render/build -DCMAKE_BUILD_TYPE=Release && cmake --build packages/render/build -j`,
  );
}

function ensureWasmAssets() {
  const mjs = path.join(RENDER_DIST_DIR, "xyo_render.mjs");
  const wasm = path.join(RENDER_DIST_DIR, "xyo_render.wasm");
  if (!fs.existsSync(mjs) || !fs.existsSync(wasm)) {
    throw new Error(
      `xyo-blocks WASM assets not found in ${RENDER_DIST_DIR}. Build them with:\n  (cd packages/render && bash scripts/build-wasm.sh)`,
    );
  }
  return { mjs, wasm };
}

function countAstBlocks(doc) {
  let count = 0;
  function visitBlock(block) {
    if (!block) return;
    count++;
    if (!Array.isArray(block.children)) return;
    for (const child of block.children) {
      if (!child) continue;
      if (child.isBlock) {
        visitBlock(child);
      } else if (child.isScript && Array.isArray(child.blocks)) {
        for (const nested of child.blocks) visitBlock(nested);
      }
    }
  }
  for (const script of doc.scripts || []) {
    for (const block of script.blocks || []) visitBlock(block);
  }
  return count;
}

async function createNodeWasmBridge({ mjs, wasm }) {
  const factoryMod = await import(pathToFileURL(mjs).href);
  const createModule = factoryMod.default ?? factoryMod;
  const mod = await createModule({ wasmBinary: fs.readFileSync(wasm) });

  const renderSvgRaw = mod.cwrap("xyo_render_svg", "number", [
    "number",
    "number",
    "number",
    "number",
    "number",
    "number",
  ]);
  const parseJsonRaw = mod.cwrap("xyo_render_parse_json", "number", ["number", "number", "number"]);
  const lastWidthRaw = mod.cwrap("xyo_render_last_width", "number", []);
  const lastHeightRaw = mod.cwrap("xyo_render_last_height", "number", []);

  function withHeapStrings(strings, fn) {
    const ptrs = [];
    try {
      for (const s of strings) {
        const len = mod.lengthBytesUTF8(s) + 1;
        const ptr = mod._xyo_render_alloc(len);
        if (!ptr) throw new Error("WASM heap allocation failed");
        mod.stringToUTF8(s, ptr, len);
        ptrs.push(ptr);
      }
      return fn(ptrs);
    } finally {
      for (const ptr of ptrs) mod._xyo_render_free(ptr);
    }
  }

  return {
    renderSvg(code, style, includeStyle = 1) {
      const svg = withHeapStrings([code, style, "en"], ([pCode, pStyle, pLangs]) => {
        const ptr = renderSvgRaw(pCode, pStyle, pLangs, 1, 0, includeStyle);
        return ptr ? mod.UTF8ToString(ptr) : "";
      });
      return { svg, width: lastWidthRaw(), height: lastHeightRaw() };
    },
    parseJson(code) {
      return withHeapStrings([code, "en"], ([pCode, pLangs]) => {
        const ptr = parseJsonRaw(pCode, pLangs, 0);
        return ptr ? mod.UTF8ToString(ptr) : "";
      });
    },
  };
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

const MIME_TYPES = {
  ".html": "text/html; charset=utf-8",
  ".js": "application/javascript; charset=utf-8",
  ".mjs": "application/javascript; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".wasm": "application/wasm",
  ".svg": "image/svg+xml",
};

function buildBrowserIndexHtml() {
  return `<!doctype html>
<html>
<head>
  <meta charset="utf-8" />
  <title>xyo-blocks vs scratchblocks benchmark</title>
</head>
<body>
  <div id="mount"></div>
  <script type="module">
    import scratchblocks from "/scratchblocks/browser.es.js";
    import createXyoRenderModule from "/xyo-render/xyo_render.mjs";

    async function initXyoWasm() {
      const mod = await createXyoRenderModule({
        locateFile: (file) => "/xyo-render/" + file,
      });

      const setMeasureCbRaw = mod.cwrap("xyo_render_set_measure_cb", null, ["number"]);
      const renderSvgRaw = mod.cwrap("xyo_render_svg", "number", [
        "number", "number", "number", "number", "number", "number",
      ]);
      const lastWidthRaw = mod.cwrap("xyo_render_last_width", "number", []);
      const lastHeightRaw = mod.cwrap("xyo_render_last_height", "number", []);

      // Match @xyo/render browser default: Canvas 2D measureText with cache
      const canvas = document.createElement("canvas");
      const ctx = canvas.getContext("2d");
      if (ctx && mod.addFunction) {
        const cache = new Map();
        const cbPtr = mod.addFunction((textPtr, textLen, fontPtr, fontLen, isS2) => {
          const text = mod.UTF8ToString(textPtr, textLen);
          const font = mod.UTF8ToString(fontPtr, fontLen);
          const key = font + "\\0" + (isS2 ? 1 : 0) + "\\0" + text;
          const hit = cache.get(key);
          if (hit !== undefined) return hit;
          ctx.font = font;
          const w = ctx.measureText(text).width;
          const out = isS2 ? ((w + 0.5) | 0) : w;
          cache.set(key, out);
          return out;
        }, "dppppi");
        setMeasureCbRaw(cbPtr);
      }

      function withHeapStrings(strings, fn) {
        const ptrs = [];
        try {
          for (const s of strings) {
            const len = mod.lengthBytesUTF8(s) + 1;
            const ptr = mod._xyo_render_alloc(len);
            if (!ptr) throw new Error("WASM heap allocation failed");
            mod.stringToUTF8(s, ptr, len);
            ptrs.push(ptr);
          }
          return fn(ptrs);
        } finally {
          for (const ptr of ptrs) mod._xyo_render_free(ptr);
        }
      }

      const domParser = new DOMParser();

      return {
        renderSvg(code, style, includeStyle) {
          const svg = withHeapStrings([code, style, "en"], ([pCode, pStyle, pLangs]) => {
            const ptr = renderSvgRaw(pCode, pStyle, pLangs, 1, 0, includeStyle);
            return ptr ? mod.UTF8ToString(ptr) : "";
          });
          return { svg, width: lastWidthRaw(), height: lastHeightRaw() };
        },
        renderDom(code, style) {
          const res = this.renderSvg(code, style, 0);
          const parsed = domParser.parseFromString(res.svg, "image/svg+xml");
          const el = document.importNode(parsed.documentElement, true);
          el.classList.add("scratchblocks-style-" + style);
          return { el, width: res.width, height: res.height, bytes: res.svg.length };
        },
      };
    }

    function measure(totalRuns, fn) {
      const samples = [];
      let lastMeta = null;
      for (let i = 0; i < totalRuns; i++) {
        const t0 = performance.now();
        lastMeta = fn();
        samples.push(performance.now() - t0);
      }
      return { samples, lastMeta };
    }

    window.__runBench = async (style, runs) => {
      const xyo = await initXyoWasm();
      const resp = await fetch("/workloads.json");
      const workloads = await resp.json();
      const totalRuns = runs + 1; // +1 warmup
      const out = {};

      for (const w of workloads) {
        const xyoSvg = measure(totalRuns, () => {
          const res = xyo.renderSvg(w.code, style, 1);
          return { bytes: res.svg.length, width: res.width, height: res.height };
        });

        const xyoDom = measure(totalRuns, () => {
          const res = xyo.renderDom(w.code, style);
          return { bytes: res.bytes, width: res.width, height: res.height, tag: res.el.tagName };
        });

        const sbDom = measure(totalRuns, () => {
          const doc = scratchblocks.parse(w.code);
          const view = scratchblocks.newView(doc, { style });
          const svg = view.render();
          svg.classList.add("scratchblocks-style-" + style);
          return { width: view.width, height: view.height, tag: svg.tagName };
        });

        const sbSvg = measure(totalRuns, () => {
          const doc = scratchblocks.parse(w.code);
          const view = scratchblocks.newView(doc, { style });
          view.render();
          const xml = view.exportSVGString();
          return { bytes: xml.length, width: view.width, height: view.height };
        });

        out[w.name] = {
          xyoWasmSvgSamples: xyoSvg.samples,
          xyoWasmDomSamples: xyoDom.samples,
          scratchblocksDomSamples: sbDom.samples,
          scratchblocksSvgSamples: sbSvg.samples,
          sanity: {
            xyo: xyoSvg.lastMeta,
            scratchblocks: sbSvg.lastMeta,
          },
        };
      }
      return out;
    };
  </script>
</body>
</html>`;
}

function startStaticServer({ scratchblocksDir, renderDistDir, workloads }) {
  const indexHtml = buildBrowserIndexHtml();
  const workloadsJson = JSON.stringify(workloads.map(({ name, code }) => ({ name, code })));

  function serveFile(res, rootDir, relPath) {
    const resolved = path.resolve(rootDir, relPath);
    if (!resolved.startsWith(path.resolve(rootDir))) {
      res.writeHead(403);
      res.end("Forbidden");
      return;
    }
    if (!fs.existsSync(resolved) || fs.statSync(resolved).isDirectory()) {
      res.writeHead(404);
      res.end("Not found");
      return;
    }
    const ext = path.extname(resolved);
    res.writeHead(200, { "content-type": MIME_TYPES[ext] || "application/octet-stream" });
    fs.createReadStream(resolved).pipe(res);
  }

  return new Promise((resolve, reject) => {
    const server = http.createServer((req, res) => {
      const urlPath = new URL(req.url, "http://127.0.0.1").pathname;
      if (urlPath === "/" || urlPath === "/index.html") {
        res.writeHead(200, { "content-type": "text/html; charset=utf-8" });
        res.end(indexHtml);
      } else if (urlPath === "/workloads.json") {
        res.writeHead(200, { "content-type": "application/json; charset=utf-8" });
        res.end(workloadsJson);
      } else if (urlPath.startsWith("/scratchblocks/")) {
        serveFile(res, scratchblocksDir, urlPath.slice("/scratchblocks/".length));
      } else if (urlPath.startsWith("/xyo-render/")) {
        serveFile(res, renderDistDir, urlPath.slice("/xyo-render/".length));
      } else {
        res.writeHead(404);
        res.end("Not found");
      }
    });
    server.on("error", reject);
    server.listen(0, "127.0.0.1", () => {
      const addr = server.address();
      resolve({ server, url: `http://127.0.0.1:${addr.port}/` });
    });
  });
}

function renderMarkdown(report) {
  const lines = [];
  lines.push("# Scratch Blocks Rendering Benchmark (`xyo-blocks` vs `scratchblocks`)");
  lines.push("");
  lines.push(`- **Date**: ${report.env.timestamp}`);
  lines.push(`- **OS**: ${report.env.os}`);
  lines.push(`- **CPU**: ${report.env.cpu} (${report.env.cores} cores)`);
  lines.push(`- **Node**: ${report.env.node}`);
  lines.push(`- **Style**: \`${report.style}\``);
  if (report.browser?.version) {
    lines.push(`- **Browser**: ${report.browser.version} (${report.browser.headless ? "headless" : "headed"})`);
  }
  lines.push(
    `- **Upstream ref**: scratchblocks/scratchblocks \`${report.repos.scratchblocks.shortSha}\` (v${report.repos.scratchblocks.version})`,
  );
  lines.push(`- **Runs per workload**: ${report.runs} (median reported)`);
  lines.push("");

  if (report.browser) {
    lines.push("## Browser (Chrome — Full Parse + SVG Render)");
    lines.push("");
    lines.push(
      "| Workload | Scripts | Blocks | `xyo-blocks` (WASM SVG) | `xyo-blocks` (WASM DOM) | `scratchblocks` (DOM) | `scratchblocks` (SVG string) | `xyo` SVG vs `scratchblocks` SVG | `xyo` DOM vs `scratchblocks` DOM |",
    );
    lines.push("|---|---:|---:|---:|---:|---:|---:|---:|---:|");
    for (const w of report.workloads) {
      const b = report.browser.results[w.name];
      lines.push(
        `| \`${w.name}\` | ${w.scripts} | ${w.blockCount} | ${formatMs(b.xyoWasmSvg.medianMs)} | ${formatMs(b.xyoWasmDom.medianMs)} | ${formatMs(b.scratchblocksDom.medianMs)} | ${formatMs(b.scratchblocksSvg.medianMs)} | ${formatSpeedup(b.scratchblocksSvg.medianMs, b.xyoWasmSvg.medianMs)} | ${formatSpeedup(b.scratchblocksDom.medianMs, b.xyoWasmDom.medianMs)} |`,
      );
    }
    lines.push("");
  }

  if (report.headless) {
    lines.push("## Headless (Node.js / Native CLI)");
    lines.push("");
    lines.push(
      "| Workload | Scripts | Blocks | `xyo-blocks` (WASM render) | `xyo-blocks` (CLI render) | `xyo-blocks` (WASM parse) | `scratchblocks` (Node parse) | Parse speedup |",
    );
    lines.push("|---|---:|---:|---:|---:|---:|---:|---:|");
    for (const w of report.workloads) {
      const h = report.headless[w.name];
      lines.push(
        `| \`${w.name}\` | ${w.scripts} | ${w.blockCount} | ${formatMs(h.xyoWasmRender.medianMs)} | ${formatMs(h.xyoCliRender.medianMs)} | ${formatMs(h.xyoWasmParse.medianMs)} | ${formatMs(h.scratchblocksParse.medianMs)} | ${formatSpeedup(h.scratchblocksParse.medianMs, h.xyoWasmParse.medianMs)} |`,
      );
    }
    lines.push("");
  }

  lines.push("## Notes");
  lines.push("");
  lines.push(
    "- **Browser**: Both `xyo-blocks` (`@xyo/render` C++/WASM) and upstream `scratchblocks` run inside the same Chrome page with real Canvas 2D `measureText` text width measurement.",
  );
  lines.push(
    "- `xyo-blocks` (WASM SVG) runs `renderSvg()` directly in C++/WASM to produce a complete standalone SVG XML string (zero DOM mutations). `xyo-blocks` (WASM DOM) additionally parses that SVG into a live `SVGSVGElement` via `DOMParser` + `document.importNode`, matching `scratchblocks.render()`.",
  );
  lines.push(
    "- `scratchblocks` (DOM) runs `parse()` + `newView().render()`. `scratchblocks` (SVG string) additionally calls `exportSVGString()` to produce a standalone SVG XML string.",
  );
  lines.push(
    "- **Headless**: `scratchblocks` SVG rendering requires a browser DOM, so Node.js headless compares parser speed (`parse()` vs `parseJson()` + `JSON.parse`) alongside `xyo-blocks` DOM-free SSR rendering (WASM and native C++20 `xyo-render` CLI).",
  );
  if (report.browser) {
    const allDimMatch = report.workloads.every((w) => {
      const s = report.browser.results[w.name]?.sanity;
      return (
        s?.xyo &&
        s?.scratchblocks &&
        Math.abs(s.xyo.width - s.scratchblocks.width) < 1e-3 &&
        Math.abs(s.xyo.height - s.scratchblocks.height) < 1e-3
      );
    });
    lines.push(
      `- **Layout parity**: ${allDimMatch ? "Exact SVG `width` × `height` match between `xyo-blocks` and `scratchblocks` across all workloads." : "See `results.json` for per-workload SVG dimensions."}`,
    );
  }
  lines.push("");
  return lines.join("\n");
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  const xyoRenderBin = findXyoRenderBinary();
  const wasmAssets = ensureWasmAssets();

  // 1. Ensure upstream scratchblocks repo is cloned
  const sbRepo = ensureRepo("scratchblocks", { update: opts.updateRepos });
  const sbPkg = JSON.parse(fs.readFileSync(path.join(sbRepo.dir, "package.json"), "utf8"));
  const sbSyntax = await import(pathToFileURL(path.join(sbRepo.dir, "syntax/index.js")).href);

  // 2. Generate deterministic scratchblocks workloads and count exact AST blocks
  const workDir = path.join(BENCHMARKS_ROOT, ".work", "blocks");
  const workloads = writeWorkloads(workDir).map((w) => {
    const doc = sbSyntax.parse(w.code);
    return {
      ...w,
      blockCount: countAstBlocks(doc),
    };
  });

  const report = {
    benchmark: "blocks",
    style: opts.style,
    mode: opts.mode,
    runs: opts.runs,
    env: getEnvInfo(),
    repos: {
      scratchblocks: {
        url: sbRepo.url,
        sha: sbRepo.sha,
        shortSha: sbRepo.shortSha,
        date: sbRepo.date,
        version: sbPkg.version || "unknown",
      },
    },
    workloads: workloads.map(({ name, scripts, blockCount, lines, bytes }) => ({
      name,
      scripts,
      blockCount,
      lines,
      bytes,
    })),
    headless: null,
    browser: null,
  };

  // 3. Headless benchmarks (Node.js WASM + Native C++ CLI + scratchblocks parser)
  if (opts.mode === "both" || opts.mode === "headless") {
    const wasmBridge = await createNodeWasmBridge(wasmAssets);
    report.headless = {};
    for (const w of workloads) {
      console.error(`[headless] ${w.name} (${w.scripts} scripts, ${w.blockCount} blocks)...`);

      const xyoWasmRender = benchSync(opts.runs, () => {
        const res = wasmBridge.renderSvg(w.code, opts.style, 1);
        if (!res.svg.startsWith("<svg")) throw new Error("Invalid xyo-blocks WASM SVG output");
      });

      const outSvg = path.join(workDir, `${w.name}.xyo.svg`);
      const xyoCliRender = benchSync(opts.runs, () => {
        const fd = fs.openSync(outSvg, "w");
        try {
          execFileSync(xyoRenderBin, ["--style", opts.style, w.filePath], {
            stdio: ["ignore", fd, "ignore"],
          });
        } finally {
          fs.closeSync(fd);
        }
      });

      const xyoWasmParse = benchSync(opts.runs, () => {
        JSON.parse(wasmBridge.parseJson(w.code));
      });

      const scratchblocksParse = benchSync(opts.runs, () => {
        sbSyntax.parse(w.code);
      });

      report.headless[w.name] = {
        xyoWasmRender,
        xyoCliRender,
        xyoWasmParse,
        scratchblocksParse,
      };
    }
  }

  // 4. Browser benchmarks (real Chrome DOM + Canvas 2D text metrics)
  if (opts.mode === "both" || opts.mode === "browser") {
    console.error(`[browser] launching Chrome (${opts.headed ? "headed" : "headless"})...`);
    const { server, url } = await startStaticServer({
      scratchblocksDir: sbRepo.dir,
      renderDistDir: RENDER_DIST_DIR,
      workloads,
    });

    try {
      const { results: rawBrowser, meta } = await withBrowserPage(
        { headless: !opts.headed },
        async (cdp, metaInfo) => {
          await cdp.navigate(url);
          const results = await cdp.evaluate(
            `window.__runBench(${JSON.stringify(opts.style)}, ${JSON.stringify(opts.runs)})`,
          );
          return { results, meta: metaInfo };
        },
      );

      const browserResults = {};
      for (const w of workloads) {
        const r = rawBrowser[w.name];
        if (!r.sanity?.xyo?.bytes || !r.sanity?.scratchblocks?.bytes) {
          throw new Error(`Sanity check failed for workload ${w.name}: ${JSON.stringify(r.sanity)}`);
        }
        // Drop first warmup sample
        browserResults[w.name] = {
          xyoWasmSvg: summarize(r.xyoWasmSvgSamples.slice(1)),
          xyoWasmDom: summarize(r.xyoWasmDomSamples.slice(1)),
          scratchblocksDom: summarize(r.scratchblocksDomSamples.slice(1)),
          scratchblocksSvg: summarize(r.scratchblocksSvgSamples.slice(1)),
          sanity: r.sanity,
        };
      }

      report.browser = {
        version: meta.version,
        headless: meta.headless,
        results: browserResults,
      };
    } finally {
      server.close();
    }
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
