#!/usr/bin/env node
/**
 * Aggregate `orz_benchmark` results into a trend report.
 *
 * Usage:
 *   node script/benchmark.mjs --binary .cmake-build/macos-arm64/orz_benchmark \
 *     [--platform macos-arm64] [--formats mod,xm] [--seconds 10] \
 *     [--out benchmarks/macos-arm64.json] [--markdown benchmarks/macos-arm64.md] \
 *     [--baseline benchmarks/macos-arm64.json] [--fail-on-regression]
 *
 * Only compare reports produced on the same machine class: the numbers are
 * wall-clock and are meant for trend detection, not absolute scores.
 * A regression is a realtime factor below 80% of the baseline or a first-chunk
 * time above 2x + 1 ms. Regressions are warnings unless `--fail-on-regression`
 * is passed (P2-1 starts as report-only).
 */
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);
const option = (name, fallback) => {
  const index = args.indexOf(name);
  if (index < 0) return fallback;
  return args[index + 1];
};
const has = name => args.includes(name);

const platform = option('--platform', `${process.platform === 'darwin' ? 'macos' : process.platform}-${process.arch}`);
const defaultBinary = resolve(root, `.cmake-build/${platform}/orz_benchmark`);
const binary = resolve(root, option('--binary', defaultBinary));
const seconds = Number(option('--seconds', '10'));
const outPath = option('--out', `benchmarks/${platform}.json`);
const markdownPath = option('--markdown', `benchmarks/${platform}.md`);
const baselinePath = option('--baseline');
const fixtures = resolve(option('--fixtures', resolve(root, 'Tests/conformance/fixtures')));
const wanted = new Set((option('--formats', '') || '').split(',').filter(Boolean));

if (!existsSync(binary)) throw new Error(`missing benchmark binary: ${binary} (build with ORZ_BUILD_TESTS=ON)`);

const manifest = JSON.parse(readFileSync(resolve(root, 'Tests/conformance/manifest.json'), 'utf8'));

function fixtureFor(entry) {
  if (entry.path) {
    const direct = resolve(fixtures, entry.path);
    if (existsSync(direct)) return direct;
  }
  const directory = resolve(fixtures, entry.format);
  if (!existsSync(directory)) return null;
  const name = readdirSync(directory).find(candidate => !candidate.startsWith('.'));
  return name ? resolve(directory, name) : null;
}

const results = {};
for (const entry of manifest.formats) {
  if (wanted.size && !wanted.has(entry.format)) continue;
  const file = fixtureFor(entry);
  if (!file) {
    results[entry.format] = { status: 'skipped', reason: entry.skipReason ?? 'fixture missing' };
    continue;
  }
  let output;
  try {
    output = execFileSync(binary, ['--format', entry.format, '--input', file, '--seconds', String(seconds)],
      { encoding: 'utf8', maxBuffer: 4 * 1024 * 1024 });
  } catch (error) {
    results[entry.format] = { status: 'failed', reason: (error.stderr || error.message).trim().split('\n')[0] };
    continue;
  }
  const line = output.split(/\r?\n/).find(candidate => candidate.trim().startsWith('{'));
  if (!line) {
    results[entry.format] = { status: 'failed', reason: 'no JSON output' };
    continue;
  }
  results[entry.format] = JSON.parse(line);
}

const report = {
  schemaVersion: 1,
  generatedBy: 'script/benchmark.mjs',
  platform,
  generatedAt: new Date().toISOString(),
  seconds,
  formats: Object.fromEntries(Object.entries(results).sort(([a], [b]) => a.localeCompare(b))),
};

const rows = Object.entries(report.formats)
  .filter(([, value]) => value && value.status === undefined)
  .map(([format, value]) => ({ format, ...value }))
  .sort((a, b) => a.realtimeFactor - b.realtimeFactor);

const problems = [];
if (baselinePath) {
  const baseline = JSON.parse(readFileSync(resolve(root, baselinePath), 'utf8'));
  for (const row of rows) {
    const previous = baseline.formats?.[row.format];
    if (!previous || previous.status !== undefined) continue;
    if (row.realtimeFactor < previous.realtimeFactor * 0.8) {
      problems.push(`${row.format}: realtime factor ${row.realtimeFactor.toFixed(1)}x is below 80% of ` +
        `baseline ${previous.realtimeFactor.toFixed(1)}x`);
    }
    if (row.firstChunkMs > previous.firstChunkMs * 2 + 1) {
      problems.push(`${row.format}: first chunk ${row.firstChunkMs.toFixed(2)}ms is above ` +
        `2x baseline ${previous.firstChunkMs.toFixed(2)}ms + 1ms`);
    }
  }
}

const jsonTarget = resolve(root, outPath);
mkdirSync(dirname(jsonTarget), { recursive: true });
writeFileSync(jsonTarget, `${JSON.stringify(report, null, 2)}\n`);

const table = [
  `# OrzAudioCore benchmark — ${platform}`,
  '',
  `Generated ${report.generatedAt} with ${seconds}s of audio per format (\`orz_benchmark\`).`,
  'Numbers are wall-clock on this host; compare only within the same machine class.',
  '',
  '| Format | Duration | Input | Create | First chunk | Realtime | Seek |',
  '|---|---:|---:|---:|---:|---:|---:|',
];
for (const row of rows) {
  const seek = row.seek ? `${row.seek.ms.toFixed(1)} ms${row.seek.fastForward ? ' (fast-forward)' : ''}` : '—';
  table.push(`| \`${row.format}\` | ${row.durationSeconds.toFixed(1)}s | ${(row.inputBytes / 1024).toFixed(0)} KiB | ` +
    `${row.createMs.toFixed(1)} ms | ${row.firstChunkMs.toFixed(2)} ms | ${row.realtimeFactor.toFixed(1)}x | ${seek} |`);
}
const skipped = Object.entries(report.formats).filter(([, value]) => value?.status);
if (skipped.length) {
  table.push('', 'Skipped:', '');
  for (const [format, value] of skipped) table.push(`- \`${format}\`: ${value.status} (${value.reason})`);
}
if (problems.length) {
  table.push('', '## Regressions vs baseline', '');
  for (const problem of problems) table.push(`- ${problem}`);
}
const markdownTarget = resolve(root, markdownPath);
mkdirSync(dirname(markdownTarget), { recursive: true });
writeFileSync(markdownTarget, `${table.join('\n')}\n`);

for (const row of rows) {
  console.log(`${row.format.padEnd(5)} ${row.realtimeFactor.toFixed(1).padStart(8)}x  create ${row.createMs.toFixed(1)}ms  ` +
    `first ${row.firstChunkMs.toFixed(2)}ms`);
}
console.log(`wrote ${outPath} and ${markdownPath}`);

if (problems.length) {
  console.error('\nbenchmark regressions:');
  for (const problem of problems) console.error(`  - ${problem}`);
  if (has('--fail-on-regression')) process.exit(1);
}
