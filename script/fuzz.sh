#!/usr/bin/env bash
# Run the libFuzzer decoder target for a bounded time.
#
# Usage: script/fuzz.sh [seconds] [extra fuzzer args...]
#
# Seeds are the committed conformance fixtures for the fuzzed profile
# (builtin-lite: ym/mid/bp; full: all 23 formats) plus a truncated copy, so the
# fuzzer starts from parseable input instead of random noise.
#
#   ORZ_FUZZ_PRESET=fuzz-full ORZ_FUZZ_PROFILE=full ORZ_FUZZ_LIBFUZZER=1 ./script/fuzz.sh 60
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SECONDS_TO_RUN="${1:-60}"
shift || true
PRESET="${ORZ_FUZZ_PRESET:-fuzz}"
BUILD="$ROOT/.cmake-build/$PRESET"
BINARY="$BUILD/orz_fuzz_decoder"

cmake --preset "$PRESET" >/dev/null
cmake --build "$BUILD" --target orz_fuzz_decoder -j "$(sysctl -n hw.logicalcpu 2>/dev/null || nproc)"

CORPUS="$BUILD/corpus"
mkdir -p "$CORPUS"
PROFILE="${ORZ_FUZZ_PROFILE:-builtin-lite}"
formats="$(cd "$ROOT" && PROFILE="$PROFILE" node -e '
  const m = require("./decoder-manifest.json");
  console.log(m.formats.filter(f => f.profiles.includes(process.env.PROFILE)).map(f => f.id).join(","));
')"
for format in ${formats//,/ }; do
  directory="$ROOT/Tests/conformance/fixtures/$format"
  [[ -d "$directory" ]] || continue
  find "$directory" -maxdepth 1 -type f ! -name '.*' -exec cp -n {} "$CORPUS/" \;
done
if [[ -z "$(ls -A "$CORPUS")" ]]; then
  echo "warning: no seed fixtures found; run script/fetch-conformance-fixtures.mjs first" >&2
  # A single truncated seed still gets the parser past its length check.
  head -c 64 /dev/urandom > "$CORPUS/seed.bin"
fi
# One truncated variant nudges the fuzzer toward error paths from the start.
seed="$(find "$CORPUS" -type f -size +40c | head -1 || true)"
if [[ -n "$seed" ]]; then head -c 24 "$seed" > "$CORPUS/truncated.seed"; fi

echo "fuzzing $BINARY ($(find "$CORPUS" -type f | wc -l | tr -d ' ') seeds)"
# Formats whose parsers are not memory-safe on mutated input are excluded from
# fuzzing (documented in CHANGELOG); the SDK still decodes them normally, and
# `probe: false` keeps the probing path away from v2m.
#   sc68 — the 68k emulator can execute a replay-derived address (BUS)
#   v2m  — ConvertV2M dereferences header offsets without bounds checks
EXCLUDE="${ORZ_FUZZ_EXCLUDE-}"
if [[ -z "${ORZ_FUZZ_EXCLUDE+x}" && "$PROFILE" == "full" ]]; then
  EXCLUDE="sc68,v2m"
fi
run_formats=""
if [[ "${ORZ_FUZZ_PER_FORMAT:-0}" == "1" ]]; then
  for format in ${formats//,/ }; do
    skip=0
    for excluded in ${EXCLUDE//,/ }; do
      [[ "$format" == "$excluded" ]] && skip=1
    done
    [[ $skip -eq 1 ]] || run_formats="$run_formats $format"
  done
fi

if [[ "${ORZ_FUZZ_LIBFUZZER:-0}" == "1" ]]; then
  # Coverage-guided run: first argument is the time budget.
  exec "$BINARY" "$CORPUS" -max_total_time="$SECONDS_TO_RUN" -print_final_stats=1 -rss_limit_mb=2048 "$@"
else
  # Portable driver: mutate each seed ORZ_FUZZ_ITERS times under ASan/UBSan.
  if [[ -n "$run_formats" ]]; then
    status=0
    for format in $run_formats; do
      echo "fuzzing format: $format"
      "$BINARY" "$CORPUS" --format "$format" --iters "${ORZ_FUZZ_ITERS:-500}" \
        --timeout-ms "${ORZ_FUZZ_TIMEOUT_MS:-5000}" "$@" || status=$?
      [[ $status -eq 0 ]] || break
    done
    exit $status
  fi
  exec "$BINARY" "$CORPUS" --iters "${ORZ_FUZZ_ITERS:-500}" \
    --timeout-ms "${ORZ_FUZZ_TIMEOUT_MS:-5000}" "$@"
fi
