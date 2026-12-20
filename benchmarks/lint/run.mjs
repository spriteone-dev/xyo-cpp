#!/usr/bin/env node
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import zlib from "node:zlib";
import { performance } from "node:perf_hooks";
import { fileURLToPath } from "node:url";

import { BENCHMARKS_ROOT, REPO_ROOT } from "../_shared/repos.mjs";
import { formatMs, formatSpeedup, getEnvInfo, summarize } from "../_shared/stats.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const LITTERBOX_DIR = path.join(BENCHMARKS_ROOT, ".repos", "LitterBox");
const LITTERBOX_URL = "https://github.com/se2p/LitterBox.git";

function parseArgs(argv) {
  const opts = {
    runs: 7,
    updateRepos: false,
    outDir: __dirname,
    xyoLintBin: null,
    litterboxJar: null,
    noLitterbox: false,
    buildLitterbox: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--runs" && argv[i + 1]) opts.runs = Math.max(1, Number(argv[++i]) || 1);
    else if (a === "--update-repos") opts.updateRepos = true;
    else if (a === "--out-dir" && argv[i + 1]) opts.outDir = path.resolve(argv[++i]);
    else if ((a === "--xyo-bin" || a === "--xyo-lint-bin") && argv[i + 1]) {
      opts.xyoLintBin = path.resolve(argv[++i]);
    } else if (a === "--litterbox-jar" && argv[i + 1]) {
      opts.litterboxJar = path.resolve(argv[++i]);
    } else if (a === "--no-litterbox") opts.noLitterbox = true;
    else if (a === "--build-litterbox") opts.buildLitterbox = true;
    else if (a === "-h" || a === "--help") {
      console.log(`Usage: node benchmarks/lint/run.mjs [options]
  --runs <N>                Measured warm iterations per workload (default: 7)
  --xyo-bin <path>          Path to xyo-lint binary (env: XYO_LINT_BIN)
  --litterbox-jar <path>    Path to a built LitterBox .full.jar (env: LITTERBOX_JAR)
  --no-litterbox            Skip LitterBox comparison even when available
  --build-litterbox         Build LitterBox with Maven before benchmarking (if needed)
  --update-repos            Update/clone benchmarks/.repos/LitterBox
  --out-dir <dir>           Output directory for results.json / results.md

Standalone measurements are written to benchmarks/lint/results.json and results.md.`);
      process.exit(0);
    }
  }
  return opts;
}

function findXyoLintBinary(opts) {
  const candidates = [
    opts.xyoLintBin,
    process.env.XYO_LINT_BIN,
    path.join(REPO_ROOT, "packages/linter/build/xyo-lint"),
    path.join(REPO_ROOT, "packages/linter/build/xyo-lint.exe"),
    path.join(REPO_ROOT, "packages/linter/build/Release/xyo-lint"),
    path.join(REPO_ROOT, "packages/linter/build/Release/xyo-lint.exe"),
  ].filter(Boolean);
  for (const p of candidates) {
    try {
      if (fs.statSync(p).isFile()) return path.resolve(p);
    } catch {
      // try next candidate
    }
  }
  throw new Error(
    `xyo-lint binary not found. Build it first:\n  cmake -S packages/linter -B packages/linter/build -DCMAKE_BUILD_TYPE=Release && cmake --build packages/linter/build -j`,
  );
}

function round(v, digits = 3) {
  const f = 10 ** digits;
  return Math.round(v * f) / f;
}

function runProcess(bin, args) {
  execFileSync(bin, args, {
    stdio: "ignore",
    maxBuffer: 64 * 1024 * 1024,
    timeout: 20_000,
    windowsHide: true,
  });
}

/**
 * Time one cold invocation (process spawn + parse + analysis + output), then
 * one discarded warmup and `runs` measured warm invocations.
 */
function benchInvocation(bin, args, runs, blockCount) {
  const coldT0 = performance.now();
  runProcess(bin, args);
  const coldMs = round(performance.now() - coldT0);

  runProcess(bin, args); // warmup (discarded)

  const samples = [];
  for (let i = 0; i < runs; i++) {
    const t0 = performance.now();
    runProcess(bin, args);
    samples.push(performance.now() - t0);
  }
  const summary = summarize(samples);
  return {
    coldMs,
    ...summary,
    opsPerSec: summary.medianMs > 0 ? round(1000 / summary.medianMs, 2) : null,
    blocksPerSec:
      blockCount > 0 && summary.medianMs > 0
        ? round((blockCount * 1000) / summary.medianMs, 2)
        : null,
  };
}

function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

// Minimal deterministic ZIP writer (single or multiple deflated entries).
const CRC_TABLE = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let c = i;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  CRC_TABLE[i] = c >>> 0;
}

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

function buildZipBuffer(entries) {
  const locals = [];
  const centrals = [];
  let offset = 0;

  for (const { name, data } of entries) {
    const nameBuf = Buffer.from(name, "utf8");
    const raw = Buffer.isBuffer(data) ? data : Buffer.from(data, "utf8");
    const comp = zlib.deflateRawSync(raw, { level: 6 });
    const crc = crc32(raw);

    const local = Buffer.alloc(30 + nameBuf.length);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(0, 6);
    local.writeUInt16LE(8, 8); // deflate
    local.writeUInt16LE(0, 10);
    local.writeUInt16LE(0, 12);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(comp.length, 18);
    local.writeUInt32LE(raw.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    local.writeUInt16LE(0, 28);
    nameBuf.copy(local, 30);

    const central = Buffer.alloc(46 + nameBuf.length);
    central.writeUInt32LE(0x02014b50, 0);
    central.writeUInt16LE(20, 4);
    central.writeUInt16LE(20, 6);
    central.writeUInt16LE(0, 8);
    central.writeUInt16LE(8, 10);
    central.writeUInt16LE(0, 12);
    central.writeUInt16LE(0, 14);
    central.writeUInt32LE(crc, 16);
    central.writeUInt32LE(comp.length, 20);
    central.writeUInt32LE(raw.length, 24);
    central.writeUInt16LE(nameBuf.length, 28);
    central.writeUInt16LE(0, 30);
    central.writeUInt16LE(0, 32);
    central.writeUInt16LE(0, 34);
    central.writeUInt16LE(0, 36);
    central.writeUInt32LE(0, 38);
    central.writeUInt32LE(offset, 42);
    nameBuf.copy(central, 46);

    locals.push(local, comp);
    centrals.push(central);
    offset += local.length + comp.length;
  }

  const centralBuf = Buffer.concat(centrals);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(0, 4);
  eocd.writeUInt16LE(0, 6);
  eocd.writeUInt16LE(entries.length, 8);
  eocd.writeUInt16LE(entries.length, 10);
  eocd.writeUInt32LE(centralBuf.length, 12);
  eocd.writeUInt32LE(offset, 16);
  eocd.writeUInt16LE(0, 20);

  return Buffer.concat([...locals, centralBuf, eocd]);
}

const HAT_TEMPLATES = [
  { opcode: "event_whenflagclicked" },
  { opcode: "event_whenkeypressed", fields: { KEY_OPTION: ["space", null] } },
  {
    opcode: "event_whenbroadcastreceived",
    fields: { BROADCAST_OPTION: ["message1", "bc1"] },
  },
  { opcode: "control_start_as_clone" },
];

const BODY_TEMPLATES = [
  { opcode: "motion_movesteps", inputs: { STEPS: [1, [4, "10"]] } },
  { opcode: "motion_turnright", inputs: { DEGREES: [1, [4, "15"]] } },
  { opcode: "motion_gotoxy", inputs: { X: [1, [4, "0"]], Y: [1, [4, "0"]] } },
  { opcode: "looks_say", inputs: { MESSAGE: [1, [10, "Hello"]] } },
  {
    opcode: "looks_sayforsecs",
    inputs: { MESSAGE: [1, [10, "Hi"]], SECS: [1, [4, "2"]] },
  },
  { opcode: "looks_nextcostume" },
  { opcode: "sound_play", inputs: { SOUND_MENU: [1, [10, "pop"]] } },
  {
    opcode: "data_setvariableto",
    inputs: { VALUE: [1, [10, "0"]] },
    fields: { VARIABLE: ["score", "v1"] },
  },
  {
    opcode: "data_changevariableby",
    inputs: { VALUE: [1, [4, "1"]] },
    fields: { VARIABLE: ["score", "v1"] },
  },
  { opcode: "control_wait", inputs: { DURATION: [1, [5, "1"]] } },
  { opcode: "control_repeat", inputs: { TIMES: [1, [6, "10"]] } },
  {
    opcode: "event_broadcast",
    inputs: { BROADCAST_INPUT: [1, [11, "message1", "bc1"]] },
  },
];

function cloneBlockParts(tpl) {
  return {
    inputs: tpl.inputs ? JSON.parse(JSON.stringify(tpl.inputs)) : {},
    fields: tpl.fields ? JSON.parse(JSON.stringify(tpl.fields)) : {},
  };
}

function generateSyntheticProject({ blockCount, seed }) {
  const rand = mulberry32(seed);
  const blocks = {};
  let seq = 0;
  const nextId = () => `b${++seq}`;
  let remaining = blockCount;
  let scriptIndex = 0;

  while (remaining > 0) {
    const col = scriptIndex % 8;
    const row = Math.floor(scriptIndex / 8);
    const x = Math.round(col * 260 - 1040 + (rand() - 0.5) * 40);
    const y = Math.round(row * 220 + (rand() - 0.5) * 40);

    // Occasional loose (orphan) block to exercise loose-block / structure checks.
    if (scriptIndex % 23 === 22) {
      const tpl = BODY_TEMPLATES[Math.floor(rand() * BODY_TEMPLATES.length)];
      const id = nextId();
      const parts = cloneBlockParts(tpl);
      blocks[id] = {
        opcode: tpl.opcode,
        next: null,
        parent: null,
        inputs: parts.inputs,
        fields: parts.fields,
        shadow: false,
        topLevel: true,
        x,
        y,
      };
      remaining--;
      scriptIndex++;
      continue;
    }

    const hatTpl = HAT_TEMPLATES[scriptIndex % HAT_TEMPLATES.length];
    const hatId = nextId();
    const hatParts = cloneBlockParts(hatTpl);
    blocks[hatId] = {
      opcode: hatTpl.opcode,
      next: null,
      parent: null,
      inputs: hatParts.inputs,
      fields: hatParts.fields,
      shadow: false,
      topLevel: true,
      x,
      y,
    };
    remaining--;

    const bodyTarget = Math.min(remaining, 4 + Math.floor(rand() * 8));
    let prevId = hatId;
    for (let k = 0; k < bodyTarget; k++) {
      const tpl = BODY_TEMPLATES[Math.floor(rand() * BODY_TEMPLATES.length)];
      const id = nextId();
      const parts = cloneBlockParts(tpl);
      blocks[prevId].next = id;
      blocks[id] = {
        opcode: tpl.opcode,
        next: null,
        parent: prevId,
        inputs: parts.inputs,
        fields: parts.fields,
        shadow: false,
        topLevel: false,
      };
      prevId = id;
      remaining--;
    }
    scriptIndex++;
  }

  return {
    targets: [
      {
        isStage: true,
        name: "Stage",
        variables: {},
        lists: {},
        broadcasts: { bc1: "message1" },
        blocks: {},
        comments: {},
        currentCostume: 0,
        costumes: [
          {
            name: "backdrop1",
            dataFormat: "svg",
            assetId: "cd21514d0531fdffb22204e0ec5ed84a",
            md5ext: "cd21514d0531fdffb22204e0ec5ed84a.svg",
            rotationCenterX: 240,
            rotationCenterY: 180,
          },
        ],
        sounds: [],
        volume: 100,
      },
      {
        isStage: false,
        name: "Sprite1",
        variables: { v1: ["score", 0] },
        lists: { l1: ["items", []] },
        broadcasts: {},
        blocks,
        comments: {},
        currentCostume: 0,
        costumes: [
          {
            name: "costume1",
            dataFormat: "svg",
            assetId: "bcf454acf82e4504149f7ffe07081dbc",
            md5ext: "bcf454acf82e4504149f7ffe07081dbc.svg",
            rotationCenterX: 48,
            rotationCenterY: 50,
          },
        ],
        sounds: [],
        volume: 100,
        visible: true,
        x: 0,
        y: 0,
        size: 100,
        direction: 90,
        draggable: false,
        rotationStyle: "all around",
      },
    ],
    monitors: [],
    extensions: [],
    meta: { semver: "3.0.0", vm: "0.2.0", agent: "xyo-lint-benchmark" },
  };
}

function countProjectStats(project) {
  let blocks = 0;
  let scripts = 0;
  for (const target of Array.isArray(project.targets) ? project.targets : []) {
    const targetBlocks = target && typeof target.blocks === "object" && target.blocks ? target.blocks : {};
    for (const block of Object.values(targetBlocks)) {
      blocks++;
      if (block && block.topLevel) scripts++;
    }
  }
  return { blocks, scripts, targets: Array.isArray(project.targets) ? project.targets.length : 0 };
}

const SYNTHETIC_WORKLOADS = [
  { name: "small", blockCount: 50, seed: 1101 },
  { name: "medium", blockCount: 500, seed: 2202 },
  { name: "large", blockCount: 5000, seed: 3303 },
];

function writeSyntheticWorkloads(workDir) {
  const results = [];
  for (const w of SYNTHETIC_WORKLOADS) {
    const project = generateSyntheticProject(w);
    const stats = countProjectStats(project);
    const jsonText = JSON.stringify(project);
    const jsonPath = path.join(workDir, `${w.name}.json`);
    const sb3Path = path.join(workDir, `${w.name}.sb3`);

    fs.writeFileSync(jsonPath, jsonText, "utf8");
    const sb3Buf = buildZipBuffer([{ name: "project.json", data: jsonText }]);
    fs.writeFileSync(sb3Path, sb3Buf);

    results.push({
      name: w.name,
      kind: "synthetic",
      format: "sb3",
      files: 1,
      targets: stats.targets,
      scripts: stats.scripts,
      blockCount: stats.blocks,
      jsonBytes: Buffer.byteLength(jsonText, "utf8"),
      sb3Bytes: sb3Buf.length,
      benchPath: sb3Path,
      jsonPath,
      sb3Path,
    });
  }
  return results;
}

function prepareRealFixtures(litterboxDir, workDir) {
  if (!litterboxDir || !fs.existsSync(litterboxDir)) return null;
  const candidateDirs = [
    path.join(litterboxDir, "src/test/resources/fixtures"),
    path.join(litterboxDir, "src/test/fixtures"),
  ];
  const candidates = [];
  const seenNames = new Set();
  for (const dir of candidateDirs) {
    if (!fs.existsSync(dir)) continue;
    let entries = [];
    try {
      entries = fs.readdirSync(dir).sort();
    } catch {
      continue;
    }
    for (const entry of entries) {
      if (!entry.endsWith(".json")) continue;
      if (seenNames.has(entry)) continue;
      const full = path.join(dir, entry);
      try {
        if (!fs.statSync(full).isFile()) continue;
      } catch {
        continue;
      }
      if (entry === "ExpressionParserTest.json") continue;
      seenNames.add(entry);
      candidates.push({ entry, full });
    }
  }
  if (candidates.length === 0) return null;

  const outDir = path.join(workDir, "real-fixtures");
  fs.rmSync(outDir, { recursive: true, force: true });
  fs.mkdirSync(outDir, { recursive: true });

  let files = 0;
  let skipped = 0;
  let blocks = 0;
  let scripts = 0;
  let targets = 0;
  let bytes = 0;

  for (const { entry, full } of candidates) {
    let project;
    let raw;
    try {
      raw = fs.readFileSync(full, "utf8");
      project = JSON.parse(raw);
    } catch {
      skipped++;
      continue;
    }
    if (!project || !Array.isArray(project.targets)) {
      skipped++;
      continue;
    }
    const stats = countProjectStats(project);
    fs.writeFileSync(path.join(outDir, entry), raw, "utf8");
    files++;
    blocks += stats.blocks;
    scripts += stats.scripts;
    targets += stats.targets;
    bytes += Buffer.byteLength(raw, "utf8");
  }
  if (files === 0) return null;

  return {
    name: "real-fixtures",
    kind: "real",
    format: "json",
    files,
    skippedFiles: skipped,
    targets,
    scripts,
    blockCount: blocks,
    jsonBytes: bytes,
    sb3Bytes: null,
    benchPath: outDir,
  };
}

function findLitterboxJar(repoDir, explicitJar) {
  const explicit = explicitJar || process.env.LITTERBOX_JAR || null;
  if (explicit) {
    try {
      if (fs.statSync(explicit).isFile()) return { jar: path.resolve(explicit), explicitMissing: null };
    } catch {
      return { jar: null, explicitMissing: explicit };
    }
  }
  if (!repoDir) return { jar: null, explicitMissing: null };
  const candidates = [];
  const scan = (dir) => {
    let entries = [];
    try {
      entries = fs.readdirSync(dir).sort();
    } catch {
      return;
    }
    for (const entry of entries) {
      if (!entry.toLowerCase().endsWith(".jar")) continue;
      if (/^original-|sources|javadoc|tests/i.test(entry)) continue;
      candidates.push(path.join(dir, entry));
    }
  };
  scan(repoDir);
  scan(path.join(repoDir, "target"));
  if (candidates.length === 0) return { jar: null, explicitMissing: null };
  candidates.sort((a, b) => {
    const af = /\.full\.jar$/i.test(a) ? 0 : 1;
    const bf = /\.full\.jar$/i.test(b) ? 0 : 1;
    return af - bf || a.localeCompare(b);
  });
  return { jar: candidates[0], explicitMissing: null };
}

function gitOutput(args, cwd) {
  return execFileSync("git", args, {
    cwd,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
  }).trim();
}

function getRepoInfo(dir, url) {
  if (!fs.existsSync(path.join(dir, ".git"))) return null;
  try {
    const sha = gitOutput(["rev-parse", "HEAD"], dir);
    const date = gitOutput(["show", "-s", "--format=%cI", "HEAD"], dir);
    return { url, sha, shortSha: sha.slice(0, 10), date };
  } catch {
    return null;
  }
}

function prepareLitterboxRepo(opts) {
  if (fs.existsSync(path.join(LITTERBOX_DIR, ".git"))) {
    if (opts.updateRepos) {
      console.error("[repos] updating LitterBox...");
      try {
        execFileSync("git", ["pull", "--ff-only"], {
          cwd: LITTERBOX_DIR,
          stdio: ["ignore", "inherit", "inherit"],
        });
      } catch (err) {
        console.error(`[repos] warning: could not update LitterBox: ${err.message}`);
      }
    }
  } else if (opts.updateRepos) {
    fs.mkdirSync(path.dirname(LITTERBOX_DIR), { recursive: true });
    console.error(`[repos] cloning LitterBox (${LITTERBOX_URL})...`);
    try {
      execFileSync(
        "git",
        ["clone", "--depth", "1", "--single-branch", LITTERBOX_URL, LITTERBOX_DIR],
        { stdio: ["ignore", "inherit", "inherit"] },
      );
    } catch (err) {
      console.error(`[repos] warning: could not clone LitterBox: ${err.message}`);
    }
  }
  return getRepoInfo(LITTERBOX_DIR, LITTERBOX_URL);
}

function detectJava() {
  const r = spawnSync("java", ["-version"], { encoding: "utf8" });
  if (r.error || r.status !== 0) return null;
  const text = `${r.stderr || ""}\n${r.stdout || ""}`.trim();
  const firstLine = text.split(/\r?\n/).find((line) => line.trim()) || "java";
  return firstLine.trim();
}

function detectMaven() {
  const r = spawnSync("mvn", ["-v"], { encoding: "utf8" });
  if (r.error || r.status !== 0) return null;
  const text = `${r.stdout || ""}\n${r.stderr || ""}`.trim();
  return text.split(/\r?\n/).find((line) => line.trim())?.trim() || "mvn";
}

function buildLitterboxJar() {
  console.error("[litterbox] building jar with Maven (this may take a while)...");
  execFileSync(
    "mvn",
    ["-q", "-f", path.join(LITTERBOX_DIR, "pom.xml"), "-DskipTests", "package"],
    { cwd: REPO_ROOT, stdio: ["ignore", "inherit", "inherit"] },
  );
}

function setupLitterbox(opts, repoMeta) {
  const info = {
    available: false,
    reason: null,
    java: null,
    jar: null,
    maven: null,
    runs: opts.runs,
    results: {},
  };

  const java = detectJava();
  info.java = java;
  const maven = detectMaven();
  info.maven = maven;

  if (opts.noLitterbox) {
    info.reason = "disabled with --no-litterbox";
    return info;
  }

  let { jar, explicitMissing } = findLitterboxJar(LITTERBOX_DIR, opts.litterboxJar);
  if (!jar && opts.buildLitterbox && java && maven && fs.existsSync(path.join(LITTERBOX_DIR, ".git"))) {
    try {
      buildLitterboxJar();
    } catch (err) {
      info.reason = `Maven build failed: ${String(err.message || err).split("\n")[0]}`;
      return info;
    }
    ({ jar, explicitMissing } = findLitterboxJar(LITTERBOX_DIR, opts.litterboxJar));
  }

  if (!java) {
    info.reason = "java not found on PATH";
    return info;
  }
  if (explicitMissing) {
    info.reason = `LitterBox jar not found at ${explicitMissing}`;
    return info;
  }
  if (!jar) {
    const repoNote = repoMeta ? "" : "benchmarks/.repos/LitterBox is not available; ";
    if (maven) {
      info.reason =
        `${repoNote}LitterBox jar is not built yet (Maven is available; run ` +
        `mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package, ` +
        `or pass --build-litterbox / --litterbox-jar <jar>)`;
    } else {
      info.reason =
        `${repoNote}LitterBox jar is not built yet and Maven is not installed ` +
        `(build with JDK 21+: mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package, ` +
        `or provide LITTERBOX_JAR)`;
    }
    return info;
  }

  info.available = true;
  info.jar = jar;
  return info;
}

function getXyoVersion(bin) {
  try {
    const out = execFileSync(bin, ["--version"], {
      encoding: "utf8",
      stdio: ["ignore", "pipe", "ignore"],
    });
    return out.trim() || null;
  } catch {
    return null;
  }
}

function formatRate(value, unit = "/s") {
  if (value == null || !Number.isFinite(value)) return "N/A";
  if (value >= 1e6) return `${(value / 1e6).toFixed(2)}M${unit}`;
  if (value >= 1e3) return `${(value / 1e3).toFixed(2)}k${unit}`;
  if (value >= 100) return `${value.toFixed(0)}${unit}`;
  if (value >= 10) return `${value.toFixed(1)}${unit}`;
  return `${value.toFixed(2)}${unit}`;
}

function renderMarkdown(report) {
  const lines = [];
  lines.push("# Scratch Linter Benchmark (`xyo-lint` vs LitterBox)");
  lines.push("");
  lines.push(`- **Date**: ${report.env.timestamp}`);
  lines.push(`- **OS**: ${report.env.os}`);
  lines.push(`- **CPU**: ${report.env.cpu} (${report.env.cores} cores)`);
  lines.push(`- **Node**: ${report.env.node}`);
  lines.push(
    `- **\`xyo-lint\`**: ${report.xyoLint.version ? `\`${report.xyoLint.version}\`` : "unknown version"}`,
  );
  if (report.repos.litterbox) {
    lines.push(
      `- **Upstream ref**: se2p/LitterBox \`${report.repos.litterbox.shortSha}\``,
    );
  } else {
    lines.push("- **Upstream ref**: se2p/LitterBox (not present in `benchmarks/.repos/`)");
  }
  lines.push(
    `- **Runs per workload**: ${report.runs} warm iterations (median/P95 reported; cold is the first timed invocation)`,
  );
  lines.push(
    `- **LitterBox**: ${report.litterbox.available ? `available (\`${path.basename(report.litterbox.jar)}\`)` : `not run — ${report.litterbox.reason}`}`,
  );
  lines.push("");

  lines.push("## Fixtures");
  lines.push("");
  lines.push(
    "| Workload | Kind | Format | Files | Targets | Scripts | Blocks | JSON bytes | SB3 bytes |",
  );
  lines.push("|---|---|---|---:|---:|---:|---:|---:|---:|");
  for (const w of report.workloads) {
    lines.push(
      `| \`${w.name}\` | ${w.kind} | ${w.format} | ${w.files} | ${w.targets} | ${w.scripts} | ${w.blockCount} | ${w.jsonBytes ?? "N/A"} | ${w.sb3Bytes ?? "N/A"} |`,
    );
  }
  lines.push("");

  lines.push("## `xyo-lint` Standalone Latency & Throughput");
  lines.push("");
  lines.push(
    "| Workload | Command | Blocks | Cold | Warm median | P95 | Ops/sec | Blocks/sec |",
  );
  lines.push("|---|---|---:|---:|---:|---:|---:|---:|");
  for (const w of report.workloads) {
    for (const cmd of ["check", "stats"]) {
      const r = report.results[w.name][cmd];
      const label = cmd === "check" ? "`check --detectors all`" : "`stats --metrics all`";
      lines.push(
        `| \`${w.name}\` | ${label} | ${w.blockCount} | ${formatMs(r.coldMs)} | ${formatMs(r.medianMs)} | ${formatMs(r.p95Ms)} | ${formatRate(r.opsPerSec)} | ${formatRate(r.blocksPerSec)} |`,
      );
    }
  }
  lines.push("");

  lines.push("## Upstream LitterBox Comparison");
  lines.push("");
  if (report.litterbox.available) {
    lines.push(
      "| Workload | Blocks | `xyo-lint` check | LitterBox check | `xyo-lint` vs LitterBox (check) | `xyo-lint` stats | LitterBox stats | `xyo-lint` vs LitterBox (stats) |",
    );
    lines.push("|---|---:|---:|---:|---:|---:|---:|---:|");
    for (const w of report.workloads) {
      const xyoCheck = report.results[w.name].check;
      const xyoStats = report.results[w.name].stats;
      const lb = report.litterbox.results[w.name] || {};
      const lbCheck = lb.check || null;
      const lbStats = lb.stats || null;
      lines.push(
        `| \`${w.name}\` | ${w.blockCount} | ${formatMs(xyoCheck.medianMs)} | ${formatMs(lbCheck?.medianMs)} | ${formatSpeedup(lbCheck?.medianMs, xyoCheck.medianMs)} | ${formatMs(xyoStats.medianMs)} | ${formatMs(lbStats?.medianMs)} | ${formatSpeedup(lbStats?.medianMs, xyoStats.medianMs)} |`,
      );
    }
    const errors = [];
    for (const w of report.workloads) {
      const lb = report.litterbox.results[w.name];
      if (!lb) continue;
      if (lb.checkError) errors.push(`- \`${w.name}\` check: ${lb.checkError}`);
      if (lb.statsError) errors.push(`- \`${w.name}\` stats: ${lb.statsError}`);
    }
    if (errors.length > 0) {
      lines.push("");
      lines.push("LitterBox invocation errors:");
      lines.push("");
      lines.push(...errors);
    }
  } else {
    lines.push("LitterBox comparison was skipped.");
    lines.push("");
    lines.push(`- **Reason**: ${report.litterbox.reason}`);
    lines.push(
      "- **How to enable**: Build the LitterBox fat jar with `mvn -f benchmarks/.repos/LitterBox/pom.xml -DskipTests package` (requires Maven and JDK 21+), or pass `--litterbox-jar <path>` / set `LITTERBOX_JAR`.",
    );
    if (report.litterbox.java) lines.push(`- **Java**: ${report.litterbox.java}`);
    if (report.litterbox.maven) lines.push(`- **Maven**: ${report.litterbox.maven}`);
  }
  lines.push("");

  lines.push("## Notes");
  lines.push("");
  lines.push(
    "- `xyo-lint` timings include full process spawn + file/ZIP I/O + parsing + all selected checks/metrics + stdout output (discarded).",
  );
  lines.push(
    "- `Cold` is the first timed invocation for that command/workload; `Warm median`/`P95` are measured after one discarded warmup.",
  );
  lines.push(
    "- `Ops/sec = 1000 / warm median ms`; `Blocks/sec = total blocks * 1000 / warm median ms` (for `real-fixtures`, blocks are summed across all JSON files in the directory).",
  );
  lines.push(
    "- Synthetic workloads are deterministic Scratch 3.0 projects generated at 50 / 500 / 5000 blocks and benchmarked as `.sb3`; `real-fixtures` benchmarks the top-level `.json` fixtures from the LitterBox test suite in a single directory invocation.",
  );
  lines.push(
    "- LitterBox runs invoke a fresh JVM per measurement on the same fixture path and include JVM startup; speedup is `LitterBox median / xyo-lint median` (>1x means `xyo-lint` is faster).",
  );
  lines.push("");
  return lines.join("\n");
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  const xyoLintBin = findXyoLintBinary(opts);
  const litterboxRepo = prepareLitterboxRepo(opts);
  const litterboxMeta = setupLitterbox(opts, litterboxRepo);

  const workDir = path.join(BENCHMARKS_ROOT, ".work", "lint");
  fs.mkdirSync(workDir, { recursive: true });

  const workloads = writeSyntheticWorkloads(workDir);
  const realFixtureWorkload = prepareRealFixtures(LITTERBOX_DIR, workDir);
  if (realFixtureWorkload) workloads.push(realFixtureWorkload);

  const report = {
    benchmark: "lint",
    runs: opts.runs,
    env: getEnvInfo(),
    repos: {
      litterbox: litterboxRepo,
    },
    xyoLint: {
      binary: xyoLintBin,
      version: getXyoVersion(xyoLintBin),
    },
    litterbox: {
      available: litterboxMeta.available,
      reason: litterboxMeta.reason,
      java: litterboxMeta.java,
      jar: litterboxMeta.jar,
      maven: litterboxMeta.maven,
      runs: litterboxMeta.runs,
      results: {},
    },
    workloads: workloads.map(
      ({
        name,
        kind,
        format,
        files,
        skippedFiles,
        targets,
        scripts,
        blockCount,
        jsonBytes,
        sb3Bytes,
      }) => ({
        name,
        kind,
        format,
        files,
        ...(skippedFiles != null ? { skippedFiles } : {}),
        targets,
        scripts,
        blockCount,
        jsonBytes,
        sb3Bytes,
      }),
    ),
    results: {},
  };

  for (const w of workloads) {
    console.error(`[xyo-lint] ${w.name} (${w.blockCount} blocks, ${w.files} file(s))...`);
    const check = benchInvocation(
      xyoLintBin,
      ["check", "--detectors", "all", w.benchPath],
      opts.runs,
      w.blockCount,
    );
    const stats = benchInvocation(
      xyoLintBin,
      ["stats", "--metrics", "all", w.benchPath],
      opts.runs,
      w.blockCount,
    );
    report.results[w.name] = { check, stats };
  }

  if (litterboxMeta.available) {
    const lb = report.litterbox;
    lb.results = {};
    for (const w of workloads) {
      console.error(`[litterbox] ${w.name} (${w.blockCount} blocks, ${w.files} file(s))...`);
      const entry = { check: null, stats: null, speedup: { check: null, stats: null } };
      try {
        entry.check = benchInvocation(
          "java",
          ["-jar", litterboxMeta.jar, "check", "--path", w.benchPath, "--detectors", "all"],
          opts.runs,
          w.blockCount,
        );
      } catch (err) {
        entry.checkError = String(err.message || err).split("\n")[0];
      }
      try {
        entry.stats = benchInvocation(
          "java",
          ["-jar", litterboxMeta.jar, "stats", "--path", w.benchPath],
          opts.runs,
          w.blockCount,
        );
      } catch (err) {
        entry.statsError = String(err.message || err).split("\n")[0];
      }
      const xyoCheck = report.results[w.name].check;
      const xyoStats = report.results[w.name].stats;
      if (entry.check && xyoCheck.medianMs > 0) {
        entry.speedup.check = round(entry.check.medianMs / xyoCheck.medianMs, 3);
      }
      if (entry.stats && xyoStats.medianMs > 0) {
        entry.speedup.stats = round(entry.stats.medianMs / xyoStats.medianMs, 3);
      }
      lb.results[w.name] = entry;
    }
  }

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
