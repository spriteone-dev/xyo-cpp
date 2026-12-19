import os from "node:os";

export function summarize(samplesMs) {
  const sorted = [...samplesMs].sort((a, b) => a - b);
  const n = sorted.length;
  const sum = sorted.reduce((acc, v) => acc + v, 0);
  const mid = Math.floor(n / 2);
  const medianMs = n % 2 === 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
  const p95Idx = Math.min(n - 1, Math.floor(n * 0.95));
  return {
    runs: n,
    minMs: round(sorted[0]),
    medianMs: round(medianMs),
    meanMs: round(sum / n),
    p95Ms: round(sorted[p95Idx]),
    maxMs: round(sorted[n - 1]),
  };
}

function round(v) {
  return Math.round(v * 1000) / 1000;
}

export function formatMs(ms) {
  if (ms == null || Number.isNaN(ms)) return "N/A";
  if (ms < 1) return `${ms.toFixed(3)} ms`;
  if (ms < 100) return `${ms.toFixed(2)} ms`;
  return `${ms.toFixed(1)} ms`;
}

export function formatSpeedup(baselineMs, targetMs) {
  if (!baselineMs || !targetMs) return "-";
  const ratio = baselineMs / targetMs;
  if (ratio >= 10) return `**${ratio.toFixed(1)}x**`;
  return `**${ratio.toFixed(2)}x**`;
}

export function getEnvInfo() {
  const cpus = os.cpus();
  return {
    os: `${os.platform()} ${os.release()} (${os.arch()})`,
    cpu: cpus[0]?.model?.trim() || "unknown",
    cores: cpus.length,
    node: process.version,
    timestamp: new Date().toISOString(),
  };
}
