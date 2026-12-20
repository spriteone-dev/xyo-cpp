import { readFile, readdir, writeFile } from 'node:fs/promises'
import { join, resolve } from 'node:path'
import {
  BENCHMARKS,
  CATEGORIES,
  CATEGORY_IDS,
} from '../scratch-bench/site/shared/benchmarks.ts'
import { geometricMean, scoreRuntime } from '../scratch-bench/site/shared/scoring.ts'

type PerfRow = { ops_per_ms: number; checksum?: string }
type ResultFile = {
  suite?: { source_hash?: string }
  host?: unknown
  runs?: { ok: boolean; data?: Record<string, PerfRow> }[]
  stats?: Record<string, { median?: number | null } | null>
}

type ConfigData = {
  runs: number
  values: Record<string, number[]>
  roundValues: Record<number, Record<string, number[]>>
  processStats: Record<string, number[]>
  checksums: Record<string, Set<string>>
}

const usage =
  'Usage: bun tools/scratchbench-rounds.ts --dir RESULTS --out-md FILE [--out-json FILE] [--pairs base:candidate,...]'

function parseArgs(args: string[]) {
  const values: Record<string, string> = {}
  for (let i = 0; i < args.length; i += 2) {
    const key = args[i]
    const value = args[i + 1]
    if (!['--dir', '--out-md', '--out-json', '--pairs'].includes(key)) throw new Error(`Unknown option ${key}`)
    if (!value || value.startsWith('--') || key in values) throw new Error(`Missing or repeated option ${key}`)
    values[key] = value
  }
  if (!values['--dir'] || !values['--out-md']) throw new Error(usage)
  return {
    dir: resolve(values['--dir']),
    outMd: resolve(values['--out-md']),
    outJson: values['--out-json'] ? resolve(values['--out-json']) : null,
    pairs: values['--pairs'] ?? '',
  }
}

function median(values: number[]) {
  const sorted = values.filter(Number.isFinite).sort((a, b) => a - b)
  if (!sorted.length) return null
  const mid = Math.floor(sorted.length / 2)
  return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2
}

const percent = (ratio: number | null) =>
  ratio === null ? '—' : `${((ratio - 1) * 100).toFixed(1)}%`
const ratioText = (ratio: number | null) => (ratio === null ? '—' : `${ratio.toFixed(3)}×`)
const numberText = (value: number | null) =>
  value === null ? '—' : value >= 1000 ? Math.round(value).toLocaleString('en-US') : value.toFixed(1)

const coreScore = (score: ReturnType<typeof scoreRuntime>) =>
  geometricMean(
    CATEGORY_IDS.filter((category) => category !== 'scheduler').flatMap((category) => {
      const value = score.categories[category].score
      return value === null ? [] : [{ value, weight: CATEGORIES[category].weight }]
    }),
  )

export async function main(args: string[]) {
  const options = parseArgs(args)
  const configs = new Map<string, ConfigData>()
  let sourceHash: string | null = null
  let host: unknown = null
  for (const file of (await readdir(options.dir)).filter((name) => name.endsWith('.json')).sort()) {
    const match = /^(.+)-r(\d+)\.json$/.exec(file)
    if (!match) continue
    const [, config, roundText] = match
    const round = Number(roundText)
    const result = JSON.parse(await readFile(join(options.dir, file), 'utf8')) as ResultFile
    const hash = result.suite?.source_hash
    if (!hash) throw new Error(`${file}: missing suite.source_hash`)
    if (sourceHash && sourceHash !== hash) throw new Error(`suite hash mismatch: ${sourceHash} vs ${hash}`)
    sourceHash ??= hash
    host ??= result.host ?? null
    let entry = configs.get(config)
    if (!entry) {
      entry = { runs: 0, values: {}, roundValues: {}, processStats: {}, checksums: {} }
      configs.set(config, entry)
    }
    for (const run of result.runs ?? []) {
      if (!run.ok || !run.data) throw new Error(`${file}: benchmark run failed`)
      entry.runs += 1
      for (const bench of BENCHMARKS) {
        const row = run.data[bench.id]
        if (!row || !(row.ops_per_ms > 0)) throw new Error(`${file}: missing ${bench.id}`)
        ;(entry.values[bench.id] ??= []).push(row.ops_per_ms)
        const roundEntry = (entry.roundValues[round] ??= {})
        ;(roundEntry[bench.id] ??= []).push(row.ops_per_ms)
        if (bench.category !== 'scheduler' && row.checksum)
          (entry.checksums[bench.id] ??= new Set()).add(row.checksum)
      }
    }
    for (const metric of ['startup_ms', 'run_ms', 'wall_ms', 'peak_rss_mb']) {
      const value = result.stats?.[metric]?.median
      if (typeof value === 'number' && Number.isFinite(value))
        (entry.processStats[metric] ??= []).push(value)
    }
  }
  if (!configs.size) throw new Error(`No <config>-r<round>.json files in ${options.dir}`)

  const medians: Record<string, Record<string, number | null>> = {}
  const scores: Record<string, ReturnType<typeof scoreRuntime>> = {}
  const coreScores: Record<string, number | null> = {}
  const roundScores: Record<string, Record<number, ReturnType<typeof scoreRuntime>>> = {}
  const roundCoreScores: Record<string, Record<number, number | null>> = {}
  for (const [config, entry] of configs) {
    medians[config] = Object.fromEntries(
      BENCHMARKS.map((bench) => [bench.id, median(entry.values[bench.id] ?? [])]),
    )
    scores[config] = scoreRuntime(medians[config])
    coreScores[config] = coreScore(scores[config])
    roundScores[config] = Object.fromEntries(
      Object.entries(entry.roundValues).map(([round, values]) => {
        const score = scoreRuntime(
          Object.fromEntries(
            BENCHMARKS.map((bench) => [bench.id, median(values[bench.id] ?? [])]),
          ),
        )
        roundCoreScores[config] ??= {}
        roundCoreScores[config][Number(round)] = coreScore(score)
        return [Number(round), score]
      }),
    )
  }

  const names = [...configs.keys()]
  const baseline = names.includes('base') ? 'base' : names[0]
  const pairs = (options.pairs || `${baseline}:${names.find((name) => name !== baseline) ?? baseline}`)
    .split(',')
    .filter(Boolean)
    .map((pair) => {
      const [base, candidate] = pair.split(':')
      if (!configs.has(base) || !configs.has(candidate)) throw new Error(`Unknown comparison pair ${pair}`)
      return { base, candidate }
    })

  const checksumMismatches: string[] = []
  for (const bench of BENCHMARKS) {
    if (bench.category === 'scheduler') continue
    const seen = new Set<string>()
    for (const entry of configs.values())
      for (const checksum of entry.checksums[bench.id] ?? []) seen.add(checksum)
    if (seen.size > 1) checksumMismatches.push(bench.id)
  }

  const pairReports = pairs.map(({ base, candidate }) => {
    const totalRatio = (scores[candidate].total ?? NaN) / (scores[base].total ?? NaN)
    const coreTotalRatio = (coreScores[candidate] ?? NaN) / (coreScores[base] ?? NaN)
    const roundTotalRatios = Object.keys(roundScores[base] ?? {})
      .map(Number)
      .filter((round) => roundScores[candidate]?.[round]?.total && roundScores[base][round].total)
      .sort((a, b) => a - b)
      .map(
        (round) =>
          (roundScores[candidate][round].total ?? NaN) / (roundScores[base][round].total ?? NaN),
      )
    const roundCoreTotalRatios = Object.keys(roundCoreScores[base] ?? {})
      .map(Number)
      .filter((round) => roundCoreScores[candidate]?.[round] && roundCoreScores[base][round])
      .sort((a, b) => a - b)
      .map(
        (round) =>
          (roundCoreScores[candidate][round] ?? NaN) / (roundCoreScores[base][round] ?? NaN),
      )
    const categories = Object.fromEntries(
      CATEGORY_IDS.map((category) => [
        category,
        (scores[candidate].categories[category].score ?? NaN) /
          (scores[base].categories[category].score ?? NaN),
      ]),
    )
    const items = BENCHMARKS.map((bench) => {
      const before = medians[base][bench.id]
      const after = medians[candidate][bench.id]
      return {
        id: bench.id,
        category: bench.category,
        base: before,
        candidate: after,
        ratio: before && after ? after / before : null,
      }
    })
    return { base, candidate, totalRatio, coreTotalRatio, roundTotalRatios, roundCoreTotalRatios, categories, items }
  })

  const pairedTotalText = (values: number[], totalRatio: number) => {
    if (values.length < 2) return ratioText(totalRatio)
    const center = median(values)
    const low = Math.min(...values)
    const high = Math.max(...values)
    return `${ratioText(center)} [${ratioText(low)}..${ratioText(high)}]`
  }

  const processMetric = (name: string, metric: string) => {
    const value = median(configs.get(name)!.processStats[metric] ?? [])
    return value === null ? '—' : numberText(value)
  }

  const lines = [
    '## macOS scratch-bench comparison',
    '',
    `suite hash: \`${sourceHash}\` · configurations: ${names.map((name) => `\`${name}\``).join(', ')}`,
    '',
    '| configuration | runs | official score | startup ms | wall ms | peak RSS MB | vs base |',
    '| --- | ---: | ---: | ---: | ---: | ---: | ---: |',
    ...names.map((name) => {
      const score = scores[name].total
      const ratio = score && scores[baseline].total ? score / scores[baseline].total : null
      return `| ${name} | ${configs.get(name)!.runs} | ${numberText(score)} | ${processMetric(name, 'startup_ms')} | ${processMetric(name, 'wall_ms')} | ${processMetric(name, 'peak_rss_mb')} | ${name === baseline ? '—' : ratioText(ratio)} |`
    }),
    '',
    '### Pairwise category ratios',
    '',
    `| comparison | official total | compute total | ${CATEGORY_IDS.join(' | ')} |`,
    `| --- | ---: | ---: | ${CATEGORY_IDS.map(() => '---:').join(' | ')} |`,
    ...pairReports.map(
      (report) =>
        `| ${report.base} → ${report.candidate} | ${pairedTotalText(report.roundTotalRatios, report.totalRatio)} | ${pairedTotalText(report.roundCoreTotalRatios, report.coreTotalRatio)} | ${CATEGORY_IDS.map(
          (category) => ratioText(report.categories[category]),
        ).join(' | ')} |`,
    ),
    '',
  ]
  for (const report of pairReports) {
    const changed = report.items
      .filter((item) => item.ratio !== null)
      .sort((a, b) => Math.abs(Math.log(b.ratio!)) - Math.abs(Math.log(a.ratio!)))
      .slice(0, 8)
    lines.push(`<details><summary>Largest workload deltas: ${report.base} → ${report.candidate}</summary>`, '')
    lines.push('| workload | base | candidate | change |', '| --- | ---: | ---: | ---: |')
    for (const item of changed)
      lines.push(
        `| ${item.id} | ${numberText(item.base ?? null)} | ${numberText(item.candidate ?? null)} | ${percent(item.ratio)} |`,
      )
    lines.push('', '</details>', '')
  }
  if (checksumMismatches.length) {
    lines.push('', `**Checksum mismatch:** ${checksumMismatches.join(', ')}`)
  } else {
    lines.push('', 'Checksums match across configurations for all non-scheduler workloads.')
  }

  const json = {
    sourceHash,
    host,
    configurations: Object.fromEntries(
      names.map((name) => [
        name,
        {
          runs: configs.get(name)!.runs,
          medians: medians[name],
          processStats: Object.fromEntries(
            Object.entries(configs.get(name)!.processStats).map(([metric, values]) => [
              metric,
              median(values),
            ]),
          ),
          score: scores[name],
        },
      ]),
    ),
    pairs: pairReports,
    checksumMismatches,
  }
  await writeFile(options.outMd, lines.join('\n') + '\n')
  if (options.outJson) await writeFile(options.outJson, JSON.stringify(json, null, 2) + '\n')
  console.log(lines.join('\n'))
  if (checksumMismatches.length) process.exitCode = 2
}

if (import.meta.main) {
  main(process.argv.slice(2)).catch((error) => {
    console.error(error instanceof Error ? error.message : String(error))
    process.exitCode = 1
  })
}
