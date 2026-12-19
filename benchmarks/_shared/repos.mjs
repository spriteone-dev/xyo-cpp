import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
export const BENCHMARKS_ROOT = path.resolve(__dirname, "..");
export const REPO_ROOT = path.resolve(BENCHMARKS_ROOT, "..");
export const REPOS_DIR = path.join(BENCHMARKS_ROOT, ".repos");

/**
 * Shared upstream repositories used across benchmarks (formatter, vm, render, etc.).
 * Cloned shallowly on demand into `benchmarks/.repos/<key>` (gitignored).
 */
export const REPO_REGISTRY = {
  "turbowarp-gui": {
    url: "https://github.com/TurboWarp/scratch-gui.git",
    branch: "develop",
    description: "TurboWarp GUI (addons including editor-devtools / Clean up Blocks+)",
  },
  "scratch-blocks": {
    url: "https://github.com/scratchfoundation/scratch-blocks.git",
    branch: "develop",
    description: "Official Scratch blocks (WorkspaceSvg.prototype.cleanUp)",
  },
  "turbowarp-vm": {
    url: "https://github.com/TurboWarp/scratch-vm.git",
    branch: "develop",
    description: "TurboWarp VM (runtime/compiler benchmarks)",
  },
  "scratch-vm": {
    url: "https://github.com/scratchfoundation/scratch-vm.git",
    branch: "develop",
    description: "Official Scratch VM (runtime benchmarks)",
  },
  "scratchblocks": {
    url: "https://github.com/scratchblocks/scratchblocks.git",
    branch: "main",
    description: "Official scratchblocks (Scratch blocks text parser and SVG renderer)",
  },
};

function git(args, cwd) {
  return execFileSync("git", args, {
    cwd,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
  }).trim();
}

/**
 * Ensure a shared upstream repository is cloned into `benchmarks/.repos/<key>`.
 * Returns metadata `{ key, dir, url, branch, sha, shortSha, date }`.
 */
export function ensureRepo(key, { update = false } = {}) {
  const spec = REPO_REGISTRY[key];
  if (!spec) {
    throw new Error(`Unknown shared repo "${key}". Known: ${Object.keys(REPO_REGISTRY).join(", ")}`);
  }
  fs.mkdirSync(REPOS_DIR, { recursive: true });
  const dir = path.join(REPOS_DIR, key);

  if (!fs.existsSync(path.join(dir, ".git"))) {
    console.error(`[repos] cloning ${key} (${spec.url})...`);
    execFileSync(
      "git",
      ["clone", "--depth", "1", "--single-branch", "--branch", spec.branch, spec.url, dir],
      { stdio: ["ignore", "inherit", "inherit"] },
    );
  } else if (update) {
    console.error(`[repos] updating ${key}...`);
    execFileSync("git", ["pull", "--ff-only"], {
      cwd: dir,
      stdio: ["ignore", "inherit", "inherit"],
    });
  }

  const sha = git(["rev-parse", "HEAD"], dir);
  const date = git(["show", "-s", "--format=%cI", "HEAD"], dir);
  return {
    key,
    dir,
    url: spec.url,
    branch: spec.branch,
    sha,
    shortSha: sha.slice(0, 10),
    date,
  };
}
