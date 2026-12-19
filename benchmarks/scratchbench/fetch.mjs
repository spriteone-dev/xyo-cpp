#!/usr/bin/env node
/**
 * Fetch latest runtime benchmark scores from https://scratchbench.mistium.com/
 * and write normalized JSON + Markdown snapshots into benchmarks/scratchbench/.
 *
 * Usage:
 *   node benchmarks/scratchbench/fetch.mjs
 */

import { writeFileSync, mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = dirname(fileURLToPath(import.meta.url));
const BASE_URL = process.env.SCRATCHBENCH_URL || 'https://scratchbench.mistium.com';

async function fetchJson(path) {
  const url = `${BASE_URL}${path}`;
  const res = await fetch(url, {
    headers: { 'user-agent': 'xyo-benchmark-fetcher/1.0' },
  });
  if (!res.ok) {
    throw new Error(`Failed to fetch ${url}: ${res.status} ${res.statusText}`);
  }
  return res.json();
}

function latestPoint(series, timestamps, versions) {
  if (!Array.isArray(series)) return null;
  for (let i = series.length - 1; i >= 0; i--) {
    if (series[i] != null) {
      return {
        score: series[i],
        timestamp: timestamps[i] ?? null,
        version: versions?.[i] ?? null,
        index: i,
      };
    }
  }
  return null;
}

function formatNumber(n) {
  if (n >= 1000) return Math.round(n).toLocaleString('en-US');
  return Number(n.toFixed(1)).toLocaleString('en-US');
}

async function main() {
  const [meta, scores] = await Promise.all([
    fetchJson('/api/meta'),
    fetchJson('/api/scores'),
  ]);

  const metaById = new Map((meta.runtimes || []).map((r) => [r.id, r]));
  const host = (meta.hosts || []).find((h) => h.id === scores.host) || meta.hosts?.[0] || null;

  const runtimes = Object.entries(scores.runtimes || {})
    .map(([id, entry]) => {
      const point = latestPoint(entry.total, scores.timestamps || [], entry.versions);
      if (!point) return null;
      const info = metaById.get(id);
      const categories = {};
      if (entry.categories && typeof entry.categories === 'object') {
        for (const [cat, arr] of Object.entries(entry.categories)) {
          const val = arr?.[point.index];
          if (val != null) categories[cat] = val;
        }
      }
      return {
        id,
        name: info?.name || id,
        kind: info?.kind || null,
        version: point.version || info?.version || null,
        score: point.score,
        timestamp: point.timestamp,
        categories,
      };
    })
    .filter(Boolean)
    .sort((a, b) => b.score - a.score);

  const output = {
    source: BASE_URL,
    fetchedAt: new Date().toISOString(),
    updatedAt: meta.updatedAt ?? scores.timestamps?.at(-1) ?? null,
    scoreVersion: scores.scoreVersion ?? meta.scoreVersion ?? null,
    weights: scores.weights ?? 'default',
    host: host
      ? {
          id: host.id,
          cpu: host.cpu,
          cores: host.cores,
          memoryGb: host.memory_gb,
          os: host.os,
        }
      : null,
    runtimes,
  };

  mkdirSync(__dirname, { recursive: true });
  const jsonPath = join(__dirname, 'results.json');
  writeFileSync(jsonPath, `${JSON.stringify(output, null, 2)}\n`, 'utf8');

  const tw = runtimes.find((r) => r.id === 'turbowarp');
  const mdLines = [
    '# ScratchBench Runtime Scores',
    '',
    `- **Source**: ${BASE_URL}`,
    `- **Updated**: ${output.updatedAt ?? 'unknown'}`,
    `- **Fetched**: ${output.fetchedAt}`,
    host ? `- **Host**: ${host.cpu} (${host.cores} cores, ${host.os})` : null,
    '',
    '| Rank | Runtime | Version | Kind | Score | vs TurboWarp |',
    '|---:|---|---|---|---:|---:|',
    ...runtimes.map((r, idx) => {
      const vsTw = tw ? `${(r.score / tw.score).toFixed(2)}x` : '-';
      return `| ${idx + 1} | ${r.name} (\`${r.id}\`) | ${r.version ?? '-'} | ${r.kind ?? '-'} | **${formatNumber(r.score)}** | ${vsTw} |`;
    }),
    '',
  ].filter((line) => line !== null);

  const mdPath = join(__dirname, 'results.md');
  writeFileSync(mdPath, `${mdLines.join('\n')}\n`, 'utf8');

  console.log(`Wrote ${runtimes.length} runtimes to ${jsonPath} and ${mdPath}`);
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
