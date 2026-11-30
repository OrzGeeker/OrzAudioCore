#!/usr/bin/env node
/**
 * ABI compatibility report for the public `orz_*` surface.
 *
 * Usage:
 *   node script/abi-report.mjs --library .cmake-build/builtin-lite/libOrzAudioCore.a \
 *                              [--out abi/abi-report.json] [--markdown abi/abi-report.md] \
 *                              [--check abi/abi-baseline.json]
 *
 * The report contains:
 *   - every exported `orz_*` symbol (the ABI surface),
 *   - `sizeof`/`alignof`/field offsets for every public struct,
 *   - the ABI version advertised by the header.
 *
 * `--check` compares a report with a committed baseline:
 *   - removed symbols are always a failure;
 *   - added symbols/fields require an ABI minor bump (or a larger major);
 *   - existing fields may not change offset or size on the same pointer width;
 *   - structs may not shrink.
 */
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync, mkdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, resolve } from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);
const option = (name, fallback) => {
  const index = args.indexOf(name);
  if (index < 0) return fallback;
  const value = args[index + 1];
  if (!value || value.startsWith('--')) throw new Error(`${name} needs a value`);
  return value;
};
const has = name => args.includes(name);

const headerPath = resolve(root, option('--header', 'Sources/OrzAudioKitCXX/include/orz_audio_core.h'));
const includeDir = dirname(headerPath);
const library = option('--library');
const outPath = option('--out');
const markdownPath = option('--markdown');
const baselinePath = option('--check');
const skipLayouts = has('--skip-layouts');

const STRUCTS = [
  'orz_decoder_config',
  'orz_stream_info',
  'orz_format_info',
  'orz_subsong_info',
  'orz_decoder_stats',
  'orz_probe_result',
];

// ── ABI version from the header ──
const header = readFileSync(headerPath, 'utf8');
const abiVersion = name => {
  const match = new RegExp(`#define\\s+ORZ_ABI_VERSION_${name}\\s+(\\d+)u?`).exec(header);
  if (!match) throw new Error(`cannot read ORZ_ABI_VERSION_${name} from ${headerPath}`);
  return Number(match[1]);
};
const abi = { major: abiVersion('MAJOR'), minor: abiVersion('MINOR') };

// ── Public symbols ──
// The header is the contract: `ORZ_API` declarations are the ABI surface. When a
// library is supplied we verify each one is actually exported, which catches
// "declared but not built" mistakes without depending on platform symbol rules.
function declaredSymbols() {
  const symbols = new Set();
  const pattern = /ORZ_API\s+[^;]*?\b(orz_[A-Za-z0-9_]+)\s*\(/g;
  for (const match of header.matchAll(pattern)) symbols.add(match[1]);
  return [...symbols].sort();
}

function nmCommand() {
  const candidates = ['llvm-nm', 'nm'];
  for (const candidate of candidates) {
    try {
      execFileSync(candidate, ['--version'], { stdio: 'ignore' });
      return candidate;
    } catch {
      // try the next one
    }
  }
  return null;
}

function exportedSymbols(path) {
  const nm = nmCommand();
  if (!nm) throw new Error('no nm/llvm-nm found; pass --skip-symbols or install binutils');
  const raw = execFileSync(nm, ['-g', '--defined-only', path], { encoding: 'utf8', maxBuffer: 64 * 1024 * 1024 });
  const symbols = new Set();
  for (const line of raw.split(/\r?\n/)) {
    const parts = line.trim().split(/\s+/);
    if (parts.length === 0 || !parts[parts.length - 1]) continue;
    // Mach-O prefixes symbols with "_"; ELF/COFF do not.
    const name = parts[parts.length - 1].replace(/^_/, '');
    if (!/^orz_[A-Za-z0-9_]+$/.test(name)) continue;
    symbols.add(name);
  }
  return [...symbols].sort();
}

// ── Struct layout via a generated C program ──
const FIELDS = {
  orz_decoder_config: ['struct_size', 'abi_version', 'subsong', 'reserved_flags', 'max_input_bytes', 'reserved'],
  orz_stream_info: ['struct_size', 'abi_version', 'sample_rate', 'channels', 'duration_seconds',
    'subsong_count', 'capabilities', 'reserved', 'format_id'],
  orz_format_info: ['struct_size', 'abi_version', 'format_id', 'display_name', 'decoder_id',
    'decoder_version', 'category', 'capabilities', 'platform_flags', 'reserved', 'group'],
  orz_subsong_info: ['struct_size', 'abi_version', 'index', 'flags', 'duration_seconds', 'title', 'reserved'],
  orz_decoder_stats: ['struct_size', 'abi_version', 'render_calls', 'rendered_frames', 'seek_calls',
    'seek_fast_forward_calls', 'subsong_selects', 'end_of_stream_count', 'input_bytes', 'reserved'],
  orz_probe_result: ['struct_size', 'abi_version', 'format_id', 'confidence', 'reserved_flags', 'reserved'],
};

function structLayouts() {
  const cc = process.env.CC || 'cc';
  const work = mkdtempSync(resolve(tmpdir(), 'orz-abi-'));
  const source = resolve(work, 'layout.c');
  const binary = resolve(work, process.platform === 'win32' ? 'layout.exe' : 'layout');
  const lines = ['#include <stddef.h>', '#include <stdio.h>', '#include "orz_audio_core.h"', 'int main(void) {'];
  for (const struct of STRUCTS) {
    lines.push(`printf("struct\\t${struct}\\t%zu\\t%zu\\n", sizeof(${struct}), _Alignof(${struct}));`);
    for (const field of FIELDS[struct]) {
      lines.push(`printf("field\\t${struct}\\t${field}\\t%zu\\t%zu\\n", offsetof(${struct}, ${field}), sizeof(((${struct} *)0)->${field}));`);
    }
  }
  lines.push('return 0;', '}');
  writeFileSync(source, `${lines.join('\n')}\n`);
  try {
    execFileSync(cc, ['-std=c11', `-I${includeDir}`, source, '-o', binary], { stdio: 'inherit' });
    const output = execFileSync(binary, { encoding: 'utf8' });
    const structs = {};
    for (const line of output.split(/\r?\n/)) {
      const parts = line.split('\t');
      if (parts[0] === 'struct') {
        structs[parts[1]] ??= { size: 0, align: 0, fields: [] };
        structs[parts[1]].size = Number(parts[2]);
        structs[parts[1]].align = Number(parts[3]);
      } else if (parts[0] === 'field') {
        structs[parts[1]].fields.push({ name: parts[2], offset: Number(parts[3]), size: Number(parts[4]) });
      }
    }
    return structs;
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}

// ── Report ──
const report = {
  schemaVersion: 1,
  generatedBy: 'script/abi-report.mjs',
  abi,
  platform: {
    os: process.platform,
    arch: process.arch,
    pointerBits: process.arch.includes('64') ? 64 : 32,
  },
};
report.symbols = declaredSymbols();
if (library) {
  const built = new Set(exportedSymbols(resolve(root, library)));
  const missing = report.symbols.filter(symbol => !built.has(symbol));
  if (missing.length) {
    console.error(`library ${library} is missing declared symbols:`);
    for (const symbol of missing) console.error(`  - ${symbol}`);
    process.exit(1);
  }
  report.verifiedLibrary = library;
}
if (!skipLayouts) report.structs = structLayouts();

if (outPath) {
  const target = resolve(root, outPath);
  mkdirSync(dirname(target), { recursive: true });
  writeFileSync(target, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`wrote ${outPath}`);
}

if (markdownPath) {
  const rows = [];
  rows.push('# OrzAudioCore ABI report', '');
  rows.push(`- ABI: ${report.abi.major}.${report.abi.minor}`);
  rows.push(`- Platform: ${report.platform.os}-${report.platform.arch} (${report.platform.pointerBits}-bit)`);
  rows.push(`- Public symbols: ${report.symbols?.length ?? 0}`, '');
  if (report.structs) {
    rows.push('| Struct | Size | Align | Fields |', '|---|---:|---:|---|');
    for (const [name, layout] of Object.entries(report.structs)) {
      rows.push(`| \`${name}\` | ${layout.size} | ${layout.align} | ${layout.fields.map(field => `${field.name}@${field.offset}`).join(', ')} |`);
    }
    rows.push('');
  }
  if (report.symbols) {
    rows.push('## Exported symbols', '', '```');
    rows.push(...report.symbols);
    rows.push('```', '');
  }
  const target = resolve(root, markdownPath);
  mkdirSync(dirname(target), { recursive: true });
  writeFileSync(target, `${rows.join('\n')}\n`);
  console.log(`wrote ${markdownPath}`);
}

// ── Baseline check ──
if (baselinePath) {
  const baseline = JSON.parse(readFileSync(resolve(root, baselinePath), 'utf8'));
  const problems = [];
  const sameWidth = baseline.platform?.pointerBits === report.platform.pointerBits;
  const baselineVersion = baseline.abi ?? { major: 0, minor: 0 };
  const bumped = report.abi.major > baselineVersion.major ||
    (report.abi.major === baselineVersion.major && report.abi.minor > baselineVersion.minor);

  if (report.abi.major < baselineVersion.major) {
    problems.push(`ABI major went backwards: ${report.abi.major} < ${baselineVersion.major}`);
  }
  if (JSON.stringify(report.abi) !== JSON.stringify(baselineVersion) && !bumped) {
    problems.push(`ABI version ${report.abi.major}.${report.abi.minor} is not newer than baseline ` +
      `${baselineVersion.major}.${baselineVersion.minor}; bump the minor before changing the surface`);
  }

  if (baseline.symbols && report.symbols) {
    const current = new Set(report.symbols);
    for (const symbol of baseline.symbols) {
      if (!current.has(symbol)) problems.push(`removed symbol: ${symbol}`);
    }
    const before = new Set(baseline.symbols);
    for (const symbol of report.symbols) {
      if (!before.has(symbol) && !bumped) problems.push(`new symbol without an ABI bump: ${symbol}`);
    }
  }

  if (baseline.structs && report.structs) {
    for (const [name, base] of Object.entries(baseline.structs)) {
      const current = report.structs[name];
      if (!current) { problems.push(`removed struct: ${name}`); continue; }
      if (current.size < base.size) problems.push(`struct shrank: ${name} (${base.size} -> ${current.size})`);
      const fields = new Map(current.fields.map(field => [field.name, field]));
      let appended = false;
      for (const [index, baseField] of base.fields.entries()) {
        const field = fields.get(baseField.name);
        if (!field) { problems.push(`removed field: ${name}.${baseField.name}`); continue; }
        if (index >= current.fields.length) { problems.push(`field moved past the end: ${name}.${baseField.name}`); continue; }
        if (current.fields[index].name !== baseField.name) {
          problems.push(`field reordered: ${name}.${baseField.name}`);
        }
        if (sameWidth && (field.offset !== baseField.offset || field.size !== baseField.size)) {
          problems.push(`field layout changed: ${name}.${baseField.name} ` +
            `(${baseField.offset}/${baseField.size} -> ${field.offset}/${field.size})`);
        }
      }
      for (const field of current.fields.slice(base.fields.length)) {
        appended = true;
        const previous = base.fields[base.fields.length - 1];
        if (sameWidth && previous && field.offset < previous.offset + previous.size) {
          problems.push(`appended field overlaps: ${name}.${field.name}`);
        }
      }
      if (appended && !bumped) problems.push(`new field without an ABI bump: ${name}`);
    }
  }

  if (problems.length) {
    console.error(`ABI check failed against ${baselinePath}:`);
    for (const problem of problems) console.error(`  - ${problem}`);
    process.exit(1);
  }
  console.log(`ABI check passed against ${baselinePath} (${report.abi.major}.${report.abi.minor}, ` +
    `${report.symbols?.length ?? 0} symbols, ${Object.keys(report.structs ?? {}).length} structs)`);
}
