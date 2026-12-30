# Changelog

## 1.6.1

### Dependencies

- Upgraded vendored **ASAP** from 8.0.0 to 8.0.1 (GPL-2.0-or-later remains
  unchanged). The manifest now records `asap` as `8.0.1` instead of
  `embedded`, so the version is visible in `build-info.json` / SBOM and the
  full/server cache fingerprint changes. SAP native seek and subsong behavior
  keep the same public API.

## 1.6.0

### Capabilities

- `d00` (DeFy Adlib Tracker) now enumerates subsongs: AdPlug is the only one of
  our OPL players that overrides `getsubsongs()`, and it is the only AdPlug
  format in the profile that can. `rad`/`hsc`/`amd` stay single-song and no
  longer pretend otherwise.
- Conformance records `subsongSelect` (selecting the first subsong) for every
  format that advertises subsongs, so the multi-song path is exercised on NSF,
  SC68 and D00.

### Platforms

- Added **macOS x86_64** artifacts (full + builtin-lite), built and
  conformance-checked on a real Intel runner.
- The Apple XCFrameworks now carry a universal `macos-arm64_x86_64` slice
  (arm64 build + x86_64 build lipo'd together), so SwiftPM binary targets work
  on Intel Macs; the `builtin-lite` XCFramework gained macOS slices too.
- Added **Linux arm64 builtin-lite** and **Windows ARM64 builtin-lite**
  (MSYS2 CLANGARM64).
- Documented the targets that are deliberately not shipped (Windows ARM64,
  Android x86 32-bit, tvOS/watchOS/visionOS, Intel macOS XCFramework slice).

### Testing

- Full-profile ASan/UBSan conformance in CI (adapters + dispatcher).
- Full-profile fuzzing (all 23 formats, fork-isolated per input with a timeout).
  Its first run found a real crash: `ConvertV2M` computes `len - 48` without a
  bounds check, so truncated input indexed with a negative offset (ASan BUS in
  `CheckV2MVersion`). V2M is now marked `probe: false` (ABI flag
  `ORZ_PLATFORM_FLAG_NO_PROBE`): `orz_probe()` and the hint fallback skip it, and
  it is only opened when the caller supplies the format hint. Its `ConvertV2M`
  parser dereferences header-derived offsets without bounds checks, so pointing
  it at arbitrary bytes is unsafe.
  Full-profile fuzzing also crashed inside SC68's 68k emulator (a mutated
  replay made it branch to a replay-derived address → ASan BUS); SC68/V2M are
  therefore excluded from the fuzz corpus until the vendors are hardened.
- Android AAR now has tests: JVM checks for the generated manifest/capability
  math, plus instrumented JNI tests (create/file-create/render/stats/subsong)
  on an emulator.
- `Docs/format-capabilities.md` is generated from the manifest and checked in CI.

## 1.5.0

ABI 1.1 (backwards compatible; older struct sizes keep working).

### Navigation

- `orz_decoder_seek()` now clamps out-of-range targets and, for formats whose
  library cannot seek, re-creates the decoder and renders forward. Advertised as
  `ORZ_CAP_SEEK_FAST_FORWARD` with a per-format `fastForwardSeek` manifest flag
  (SID, V2M, MIDI, AHX/THX and AdPlug opt out: emulation is too slow for a
  progress bar). `orz_decoder_cancel()` aborts the fast-forward.
- Native seek added for SAP (`ASAP_Seek`), SPC (`gme_seek`) and SC68 (index into
  the materialized PCM).
- `orz_get_subsong_info()` reports per-subsong `title`, `duration_seconds` and
  `ORZ_SUBSONG_FLAG_DEFAULT`. Implemented for libopenmpt, gme (NSF/SPC), SID,
  SAP and SC68. `stream_info.subsong_count` is now real for those formats.

### Input and format detection

- `orz_decoder_create_file_v1()` opens a file directly (mmap where possible,
  read fallback) so callers no longer need the whole input in RAM. WASM returns
  `ORZ_ERROR_UNSUPPORTED_OPERATION`.
- `format_hint` is now a hint: unknown or rejected hints fall back to probing
  the registry, and `stream_info.format_id` reports the format that actually
  opened the stream.

### Tooling

- `Tests/Benchmarks/benchmark.c` + `script/benchmark.mjs` produce per-format
  create/first-chunk/realtime/seek numbers as JSON and Markdown
  (`benchmarks/<platform>.{json,md}`); the full-profile CI job uploads them next
  to the conformance reports. Report-only: thresholds are opt-in via
  `--baseline ... --fail-on-regression`.
- `script/generate-export-map.mjs` derives the ELF version script from the
  public header (a stale map hid ABI 1.1 symbols in shared builds), and the
  generator asserts the Kotlin manifest row arity against the binding's data
  class.
- `script/abi-report.mjs` snapshots the public `orz_*` surface and struct
  layouts, checks it against `abi/abi-baseline.json` in CI, and ships
  `metadata/abi-report.json` inside native artifacts.

### Streaming wrapper

- Added `OrzAudioCoreStream` (SwiftPM product + source target inside the Apple
  full archive): one decode thread feeding a bounded ring, non-blocking
  `read(into:frames:)` for realtime sinks, queued `seek`/`selectSubsong`, pause
  that keeps buffered PCM, underrun/max-buffer diagnostics and a bounded
  `close()`. It uses the C ABI only, so the same source compiles against
  `OrzAudioKitCXX` and the XCFramework `OrzAudioCore` module.

### Metadata and observability

- `orz_format_info.group` reports the presentation bucket
  (`modules`/`retro`/`synth`/`standard`/`other`) straight from
  `decoder-manifest.json`, so clients no longer re-derive it from `category`.
- `orz_decoder_get_stats()` exposes per-handle counters (render calls, rendered
  frames, seek calls, fast-forward seeks, subsong selects, EOS hits, input
  bytes) for pressure tests and performance baselines; conformance now records
  them and the Swift/Kotlin/TypeScript bindings surface them.

### Compatibility

- `orz_stream_info.format_id` is appended after the reserved block. Callers that
  declare the 1.0 `struct_size` keep working untouched.
- Capability bits are derived from `decoder-manifest.json` (`seek`, `subsong`,
  `fastForwardSeek`); `audio_engine.c` no longer hardcodes NAV/BASE caps.
- New `orz_abi_v11` consumer test covers file creation, hint probing, subsong
  metadata, seek clamping and struct-size compatibility.

## 1.4.0

### SDK metadata and cache namespaces

- `orz_build_info()` now returns `profile`, `formats`, `decoders`, `cacheNamespace`
  and the backwards-compatible `fingerprint` (alias of `cacheNamespace`).
- `cacheNamespace = orzaudio-<version>-<profile>-<decoderSetHash>`; decoder
  patches invalidate cached PCM.
- Added `metadata/build-info.json`, `metadata/artifact.json`, SBOM and license
  collection to every artifact, and `orz_artifact_probe` /
  `script/verify-artifact.mjs` for runtime-vs-metadata checks.
- Added the schema-v1 downstream lockfile, `script/generate-lockfile.mjs` and
  `script/verify-lockfile.mjs`; legacy 1.3.x lockfiles remain readable with
  `--allow-legacy`.

### Apple

- Added full-profile iOS device, iOS simulator and macOS arm64 static slices,
  `script/build-ios.sh`, `script/package-apple-sdk.sh` and a generated SwiftPM
  binary-target `Package.swift`.
- Every xcframework slice ships a `module.modulemap`; package archives carry
  metadata, SBOM and licenses.

### Windows

- Added native x86_64 **full** profile built with MSYS2/MinGW64: DLL + MinGW
  import library + COFF import library, same 23 formats and cache namespace as
  other full profiles.
- `windows-full` CI/release runs the 23-format conformance suite on Windows and
  compares it with Linux before publish. `windows-lite` remains Apache-2.0.

### Android

- Added official `SDK/Android` AAR (`com.orzgeeker:audio-core-android`) with
  Kotlin API, JNI bridge, consumer rules, 16KB page alignment and bundled
  metadata/licenses. `script/build-android-aar.sh` builds it from the merged
  core archive.

### Web

- Added official `worker` + `worklet` exports and protocol v1 (ring-buffer
  control slots, seek/stop/cancel, underrun accounting) with a transfer-mode
  fallback when SharedArrayBuffer is unavailable.
- Added `buildInfo()` / `supportedFormats()` bindings and protocol tests.

### Conformance

- Added `Tests/conformance` harness, pinned fixture manifest/fetch script and
  `script/run-conformance.mjs` / `script/compare-conformance.mjs`.
- Reports cover probe, stream info, PCM hashes, seek, subsongs, cancel and build
  info for every full-profile format; `thx` shares the ahx fixture.
- Release CI compares native, Apple and Web reports before publishing.

### Docs

- New platform guides: `Docs/apple.md`, `Docs/web.md`, `Docs/windows.md`,
  `Docs/consumer-matrix.md`, `Docs/licensing.md`, `Docs/lockfile.md`, plus an
  artifact decision table in the README.
