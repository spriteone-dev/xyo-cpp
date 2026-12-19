#!/usr/bin/env node
import { spawnSync } from 'node:child_process';
import { resolveBinaryPath } from '../index.mjs';

const binPath = resolveBinaryPath();
const result = spawnSync(binPath, process.argv.slice(2), {
  stdio: 'inherit',
  windowsHide: false,
});

if (result.error) {
  console.error(`[xyo] failed to execute ${binPath}: ${result.error.message}`);
  process.exit(1);
}

if (result.signal) {
  process.kill(process.pid, result.signal);
}

process.exit(result.status ?? 1);
