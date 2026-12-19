import fs from "node:fs";
import path from "node:path";

function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const HATS = [
  () => "when flag clicked",
  (r) => `when [${pick(r, ["space", "up arrow", "down arrow", "right arrow", "left arrow", "a"])} v] key pressed`,
  (r, i) => `when I receive [tick_${i % 12} v]`,
  () => "when I start as a clone",
  (r, i) => `define step_${i} (dx) (dy) <grounded>`,
];

const VARS = ["score", "speed", "vx", "vy", "health", "timer_acc", "index", "count", "level"];
const LISTS = ["enemies", "particles", "queue", "history", "tiles"];
const COSTUMES = ["idle", "walk1", "walk2", "jump", "hit"];
const SOUNDS = ["Meow", "Pop", "Laser", "Jump", "Coin"];
const COLORS = ["#4c97ff", "#ff6680", "#ffab19", "#59c059", "#9966ff"];

function pick(rand, arr) {
  return arr[Math.floor(rand() * arr.length)];
}

function numExpr(rand, depth = 0) {
  if (depth >= 2 || rand() < 0.45) {
    const k = rand();
    if (k < 0.45) return `(${Math.floor(rand() * 200) - 50})`;
    if (k < 0.85) return `(${pick(rand, VARS)})`;
    return `(item (${Math.floor(rand() * 10) + 1}) of [${pick(rand, LISTS)} v])`;
  }
  const op = pick(rand, ["+", "-", "*", "/"]);
  return `(${numExpr(rand, depth + 1)} ${op} ${numExpr(rand, depth + 1)})`;
}

function boolExpr(rand, depth = 0) {
  const k = rand();
  if (depth < 1 && k < 0.25) {
    return `<${boolExpr(rand, depth + 1)} ${pick(rand, ["and", "or"])} ${boolExpr(rand, depth + 1)}>`;
  }
  if (k < 0.5) {
    return `<${numExpr(rand, 1)} ${pick(rand, [">", "<", "="])} ${numExpr(rand, 1)}>`;
  }
  if (k < 0.72) {
    return `<touching [${pick(rand, ["edge", "mouse-pointer", "Sprite2"])} v]?>`;
  }
  if (k < 0.88) {
    return `<key [${pick(rand, ["space", "left arrow", "right arrow"])} v] pressed?>`;
  }
  return `<not <(${pick(rand, VARS)}) = (0)>>`;
}

function strExpr(rand) {
  if (rand() < 0.5) {
    return `(join [${pick(rand, ["score: ", "hp=", "lvl ", "item:"])}] (${pick(rand, VARS)}))`;
  }
  return `[${pick(rand, ["ready", "go", "tick", "hit", "done"])}]`;
}

function simpleStatement(rand, idx) {
  const roll = rand();
  if (roll < 0.12) return `move ${numExpr(rand, 1)} steps`;
  if (roll < 0.22) return `turn ${rand() < 0.5 ? "cw" : "ccw"} (${Math.floor(rand() * 90) + 1}) degrees`;
  if (roll < 0.34) return `go to x: ${numExpr(rand, 1)} y: ${numExpr(rand, 1)}`;
  if (roll < 0.44) return `change [${pick(rand, VARS)} v] by ${numExpr(rand, 1)}`;
  if (roll < 0.56) return `set [${pick(rand, VARS)} v] to ${numExpr(rand, 0)}`;
  if (roll < 0.65) return `say ${strExpr(rand)} for (${(1 + Math.floor(rand() * 3))}) secs`;
  if (roll < 0.73) return `switch costume to [${pick(rand, COSTUMES)} v]`;
  if (roll < 0.81) return `add ${numExpr(rand, 1)} to [${pick(rand, LISTS)} v]`;
  if (roll < 0.88) return `start sound [${pick(rand, SOUNDS)} v]`;
  if (roll < 0.94) return `set pen color to [${pick(rand, COLORS)}]`;
  return `broadcast [ev_${idx % 8} v]`;
}

function generateScript(rand, scriptIdx, avgBodyLen) {
  const lines = [];
  const hat = HATS[scriptIdx % HATS.length](rand, scriptIdx);
  lines.push(scriptIdx % 7 === 0 ? `${hat} // script #${scriptIdx}` : hat);

  const targetSteps = Math.max(3, Math.round(avgBodyLen * (0.65 + rand() * 0.7)));
  let emitted = 0;

  while (emitted < targetSteps) {
    const roll = rand();
    if (roll < 0.16 && targetSteps - emitted >= 3) {
      lines.push(`repeat (${Math.floor(rand() * 20) + 2})`);
      const inner = 2 + Math.floor(rand() * 3);
      for (let k = 0; k < inner; k++) {
        lines.push(`  ${simpleStatement(rand, scriptIdx + emitted + k)}`);
      }
      lines.push("end");
      emitted += inner + 1;
    } else if (roll < 0.3 && targetSteps - emitted >= 4) {
      lines.push(`if ${boolExpr(rand, 0)} then`);
      const thenLen = 1 + Math.floor(rand() * 2);
      for (let k = 0; k < thenLen; k++) {
        lines.push(`  ${simpleStatement(rand, scriptIdx + emitted + k)}`);
      }
      lines.push("else");
      const elseLen = 1 + Math.floor(rand() * 2);
      for (let k = 0; k < elseLen; k++) {
        lines.push(`  ${simpleStatement(rand, scriptIdx + emitted + thenLen + k)}`);
      }
      lines.push("end");
      emitted += thenLen + elseLen + 1;
    } else if (roll < 0.38 && targetSteps - emitted >= 3) {
      lines.push(`repeat until ${boolExpr(rand, 1)}`);
      lines.push(`  ${simpleStatement(rand, scriptIdx + emitted)}`);
      lines.push(`  change [index v] by (1)`);
      lines.push("end");
      emitted += 3;
    } else {
      lines.push(simpleStatement(rand, scriptIdx + emitted));
      emitted += 1;
    }
  }

  return lines.join("\n");
}

/**
 * Generate a deterministic scratchblocks text document.
 */
export function generateScratchblocksCode({ scripts, avgBodyLen = 8, seed = 42 }) {
  const rand = mulberry32(seed);
  const parts = [];
  for (let i = 0; i < scripts; i++) {
    parts.push(generateScript(rand, i, avgBodyLen));
  }
  return parts.join("\n\n") + "\n";
}

export const WORKLOAD_SPECS = [
  { name: "small", scripts: 8, avgBodyLen: 7, seed: 101 },
  { name: "medium", scripts: 35, avgBodyLen: 8, seed: 202 },
  { name: "large", scripts: 120, avgBodyLen: 9, seed: 303 },
  { name: "xlarge", scripts: 300, avgBodyLen: 9, seed: 404 },
];

export function writeWorkloads(workDir) {
  fs.mkdirSync(workDir, { recursive: true });
  const results = [];
  for (const spec of WORKLOAD_SPECS) {
    const code = generateScratchblocksCode(spec);
    const filePath = path.join(workDir, `${spec.name}.sb`);
    fs.writeFileSync(filePath, code, "utf8");
    const lines = code.trim().split("\n").length;
    results.push({
      name: spec.name,
      scripts: spec.scripts,
      lines,
      bytes: Buffer.byteLength(code, "utf8"),
      filePath,
      code,
    });
  }
  return results;
}
