#!/usr/bin/env node
// Stages main + platform-specific npm packages into an output directory with
// rewritten versions and optionalDependencies (never mutates git-tracked files).
import fs from 'node:fs';
import path from 'node:path';

const REPO_URL = 'https://github.com/spriteone-dev/xyo-cpp.git';
const HOMEPAGE = 'https://github.com/spriteone-dev/xyo-cpp';

const PLATFORMS = {
  'linux-x64-gnu': { os: ['linux'], cpu: ['x64'], libc: ['glibc'] },
  'darwin-arm64': { os: ['darwin'], cpu: ['arm64'] },
  'darwin-x64': { os: ['darwin'], cpu: ['x64'] },
  'win32-x64': { os: ['win32'], cpu: ['x64'] },
};

const PACKAGE_DEFS = {
  'xyo-plus': {
    npmName: '@spriteone-dev/xyo',
    srcDir: 'packages/plus/npm',
    kind: 'cli',
    binName: 'xyo',
  },
  'xyo-fmt': {
    npmName: '@spriteone-dev/xyo-fmt',
    srcDir: 'packages/formatter/npm',
    kind: 'napi-wasm',
    addonName: 'xyo_fmt.node',
    wasmPrefix: 'xyo_fmt_wasm',
  },
  'xyo-optimizer': {
    npmName: '@spriteone-dev/xyo-optimizer',
    srcDir: 'packages/optimizer/npm',
    kind: 'napi-wasm',
    addonName: 'xyo_optimizer.node',
    wasmPrefix: 'xyo_optimizer_wasm',
  },
};

function parseArgs(argv) {
  const args = {};
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i];
    if (a.startsWith('--')) {
      const k = a.slice(2);
      const v = argv[i + 1];
      if (!v || v.startsWith('--')) {
        args[k] = true;
      } else {
        args[k] = v;
        i++;
      }
    }
  }
  return args;
}

function copyDir(src, dst) {
  fs.mkdirSync(dst, { recursive: true });
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    const s = path.join(src, entry.name);
    const d = path.join(dst, entry.name);
    if (entry.isDirectory()) {
      copyDir(s, d);
    } else {
      fs.copyFileSync(s, d);
    }
  }
}

function main() {
  const args = parseArgs(process.argv);
  const pkgKey = args.package;
  const version = args.version;
  const artifactsDir = args.artifacts;
  const outDir = args.out;

  if (!pkgKey || !PACKAGE_DEFS[pkgKey] || !version || !outDir) {
    console.error(
      'Usage: node tools/npm/stage-packages.mjs --package <xyo-plus|xyo-fmt|xyo-optimizer> --version <x.y.z> --artifacts <dir> --out <dir>'
    );
    process.exit(1);
  }

  const def = PACKAGE_DEFS[pkgKey];
  fs.rmSync(outDir, { recursive: true, force: true });
  fs.mkdirSync(outDir, { recursive: true });

  const publishedOrder = [];
  const optDeps = {};

  // 1. Stage platform-specific packages
  for (const [triple, meta] of Object.entries(PLATFORMS)) {
    const platPkgName = `${def.npmName}-${triple}`;
    const platDir = path.join(outDir, `${pkgKey}-${triple}`);
    fs.mkdirSync(platDir, { recursive: true });

    let files = [];
    if (def.kind === 'cli') {
      const isWin = triple.startsWith('win32');
      const binFile = isWin ? `${def.binName}.exe` : def.binName;
      const srcBin = path.join(artifactsDir, `${pkgKey}-${triple}`, binFile);
      if (!fs.existsSync(srcBin)) {
        console.warn(`[stage] skipping ${platPkgName} (missing ${srcBin})`);
        continue;
      }
      const dstBinDir = path.join(platDir, 'bin');
      fs.mkdirSync(dstBinDir, { recursive: true });
      const dstBin = path.join(dstBinDir, binFile);
      fs.copyFileSync(srcBin, dstBin);
      if (!isWin) fs.chmodSync(dstBin, 0o755);
      files = ['bin/'];
    } else {
      const srcAddon = path.join(artifactsDir, `${pkgKey}-${triple}`, def.addonName);
      if (!fs.existsSync(srcAddon)) {
        console.warn(`[stage] skipping ${platPkgName} (missing ${srcAddon})`);
        continue;
      }
      fs.copyFileSync(srcAddon, path.join(platDir, def.addonName));
      files = [def.addonName];
    }

    const platPkgJson = {
      name: platPkgName,
      version,
      description: `Prebuilt native binary for ${def.npmName} (${triple}).`,
      license: 'MIT',
      os: meta.os,
      cpu: meta.cpu,
      ...(meta.libc ? { libc: meta.libc } : {}),
      files,
      repository: {
        type: 'git',
        url: REPO_URL,
      },
      homepage: HOMEPAGE,
      publishConfig: {
        access: 'public',
      },
    };
    fs.writeFileSync(
      path.join(platDir, 'package.json'),
      JSON.stringify(platPkgJson, null, 2) + '\n'
    );
    optDeps[platPkgName] = version;
    publishedOrder.push(platDir);
  }

  // 2. Stage main package
  const mainDir = path.join(outDir, pkgKey);
  copyDir(def.srcDir, mainDir);

  if (def.kind === 'napi-wasm') {
    const wasmSrcDir = path.join(artifactsDir, `${pkgKey}-wasm`);
    const wasmDstDir = path.join(mainDir, 'wasm');
    fs.mkdirSync(wasmDstDir, { recursive: true });
    for (const ext of ['.mjs', '.wasm']) {
      const f = `${def.wasmPrefix}${ext}`;
      const src = path.join(wasmSrcDir, f);
      if (!fs.existsSync(src)) {
        throw new Error(`Missing required WASM artifact: ${src}`);
      }
      fs.copyFileSync(src, path.join(wasmDstDir, f));
    }
  }

  const mainPkgPath = path.join(mainDir, 'package.json');
  const mainPkg = JSON.parse(fs.readFileSync(mainPkgPath, 'utf8'));
  mainPkg.version = version;
  mainPkg.optionalDependencies = optDeps;
  fs.writeFileSync(mainPkgPath, JSON.stringify(mainPkg, null, 2) + '\n');
  publishedOrder.push(mainDir);

  // Write publish manifest (platform packages first, main package last)
  fs.writeFileSync(
    path.join(outDir, 'publish-order.json'),
    JSON.stringify(publishedOrder, null, 2) + '\n'
  );
  console.log(`[stage] staged ${publishedOrder.length} packages for ${def.npmName}@${version}`);
}

main();
