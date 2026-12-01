# Consumer matrix

Last updated for SDK 1.6.0. "Formats" is the runtime format count; the
`decoder-manifest.json` profile list is the source of truth.

## Platform × profile

Published = a prebuilt asset on the GitHub Release, built and conformance-checked in
CI. Source = buildable from this repository, but not shipped as a binary.
`main` may describe the next version before its release tag exists; the assets on a
given Release always match its tag.

| Platform | Profile | Formats | Distribution | Official binding |
|---|---|---|---|---|
| macOS arm64 | `full` | 23 | **Published** `OrzAudioCore-<ver>-macos-arm64-full.tar.gz` | Swift source package, C ABI |
| macOS x86_64 | `full` | 23 | **Published** `OrzAudioCore-<ver>-macos-x86_64-full.tar.gz` | C ABI, Swift source package (no `macos-x86_64` XCFramework slice) |
| macOS arm64 / x86_64 | `builtin-lite` | 3 | **Published** `OrzAudioCore-<ver>-macos-<arch>-builtin-lite.tar.gz` | Swift source package (`swift build`), C ABI |
| Linux x86_64/arm64 | `server` | 23 | **Published** `OrzAudioCore-<ver>-linux-<arch>-server.tar.gz` | C ABI, CMake package |
| Linux x86_64/arm64 | `builtin-lite` | 3 | **Published** `OrzAudioCore-<ver>-linux-<arch>-builtin-lite.tar.gz` | CMake package |
| iOS device/simulator | `full` | 23 | **Published** `OrzAudioCore-<ver>-apple-full.xcframework.zip` (iOS + macOS arm64 slices) | Swift binary target |
| iOS device/simulator | `builtin-lite` | 3 | **Published** `OrzAudioCore-<ver>-apple-builtin-lite.xcframework.zip` | Swift source/binary target |
| Android arm64-v8a/armeabi-v7a/x86_64 | `full` | 23 | **Published** `OrzAudioCore-<ver>-android-full.tar.gz`, `.aar` | Kotlin `com.orzgeeker:audio-core-android` |
| Web (Chrome/Safari/Firefox) | `full` + `builtin-lite` | 23 / 3 | **Published** `OrzAudioCore-<ver>-web-full.tgz` | npm `@orzmusic/audio-core` |
| Windows x86_64 | `full` | 23 | **Published** `OrzAudioCore-<ver>-windows-x86_64-full.tar.gz` | C ABI (DLL + import lib) |
| Windows x86_64 | `builtin-lite` | 3 | **Published** `OrzAudioCore-<ver>-windows-x86_64-builtin-lite.tar.gz` | C ABI (see [windows.md](windows.md)) |

### Not supported (by design, not shipped)

| Target | Why |
|---|---|
| Windows ARM64 (`windows-11-arm`) | The third-party decoder archives (`libopenmpt`, `gme`, `sidplayfp`, …) are only built for x86_64 MinGW; `builtin-lite` could be built but has no consumer yet. |
| Android x86 (32-bit) | Android has required 64-bit ABI support for years; only `arm64-v8a`, `armeabi-v7a`, `x86_64` are built. |
| tvOS / watchOS / visionOS | The Apple artifact ships `ios-arm64`, `ios-arm64_x86_64-simulator`, `macos-arm64`; audio playback on those platforms is out of scope. |
| Intel macOS + Apple XCFramework | The xcframework has no `macos-x86_64` slice; Intel Macs use the native tarball or build the SwiftPM source package. |
| macOS arm64 + `builtin-lite` binary | `builtin-lite` is pure Swift/C source; `swift build` is the supported path (the `builtin-lite` tarballs exist for Linux/Windows/macOS-x86_64 packaging parity). |

`server` and `full` contain the same formats and decoder versions but have
different `cacheNamespace` values (`orzaudio-…-server-…` vs `…-full-…`) because
the profile participates in the hash. Do not mix server-decoded PCM caches with
client-side full-profile caches.

## Format × profile

| Decoder | Formats | License | builtin-lite | full/server |
|---|---|---|---|---|
| libopenmpt | xm mod it s3m mo3 mtm fc13 fc14 | BSD-3-Clause | — | ✓ |
| gme | nsf spc | LGPL-2.1-or-later | — | ✓ |
| sidplayfp | sid | GPL-2.0-or-later | — | ✓ |
| asap | sap | GPL-2.0-or-later | — | ✓ |
| sc68 | sc68 | GPL-3.0-or-later | — | ✓ |
| v2m-player | v2m | Artistic-2.0 | — | ✓ |
| ahx2play | ahx thx | BSD-3-Clause | — | ✓ |
| adplug/libbinio | rad d00 hsc amd | LGPL-2.1-or-later | — | ✓ |
| ym6 (lhasa) | ym | Apache-2.0 / ISC | ✓ | ✓ |
| midi | mid | Apache-2.0 | ✓ | ✓ |
| soundmon | bp | Apache-2.0 | ✓ | ✓ |

Counts: builtin-lite 3, full/server 23.

## Binding surface

| Capability | C ABI | Swift | Kotlin | TypeScript |
|---|---|---|---|---|
| ABI/build info | `orz_build_info()` | `AudioDecoder.buildInfoObject` | `OrzAudioCore.buildInfoObject` | `buildInfo(module)` |
| Profile / formats | `orz_get_format_info()` | `supportedFormats` | `supportedFormats` | `supportedFormats(module)` |
| Cache namespace | JSON `cacheNamespace` | `AudioDecoder.cacheNamespace` | `OrzAudioCore.cacheNamespace` | `buildInfo().cacheNamespace` |
| Probe | `orz_probe()` | `AudioDecoder.probe` | `OrzAudioCore.probe` | use `createDecoder` / binding |
| Render/seek/subsong/cancel | v1 handle API | `AudioDecoder` | `AudioDecoder` | `AudioDecoder` |
| File-backed create (ABI 1.1) | `orz_decoder_create_file_v1()` | `AudioDecoder(contentsOfFile:format:)` | `OrzAudioCore.createDecoderFromFile()` | — (WASM cannot map files) |
| Stream format (ABI 1.1) | `orz_stream_info.format_id` | `info.formatID` | `info.formatID` | `info.formatId` |
| Subsong metadata (ABI 1.1) | `orz_get_subsong_info()` | `subsongInfo(_:)` | `AudioDecoder.subsongInfo()` | `subsongInfo(index)` |
| Emulated seek flag (ABI 1.1) | `ORZ_CAP_SEEK_FAST_FORWARD` | `info.supportsFastForwardSeek` | `info.supportsFastForwardSeek` | `info.supportsFastForwardSeek` |
| Format group (ABI 1.1) | `orz_format_info.group` | `DecoderFormatInfo.group` | `DecoderFormatInfo.group` | `FormatInfo.group` |
| Handle stats (ABI 1.1) | `orz_decoder_get_stats()` | `stats()` | `stats()` | `stats()` |
| Streaming bridge | — | `PCMStream` (OrzAudioCoreStream) | `PcmStream` | `worker` + `worklet` |

## Cross-platform gates

Every native artifact carries `metadata/abi-report.json` (public `ORZ_API` symbols
plus struct layouts for that platform); `script/abi-report.mjs --check
abi/abi-baseline.json` is a CI gate for accidental ABI breaks.

CI also links the `builtin-lite` xcframework into an iOS simulator executable
(`script/smoke-apple-simulator.sh`), compiles `OrzAudioCoreStream` against the
same slice, and runs both through `simctl spawn` — this covers the modulemap,
headers, static link path and the simulator runtime, not just compilation.

CI also runs a ThreadSanitizer job (`sanitize-tsan`) covering two interleaved
handles of the same format plus 12 parallel decoders, because
`ORZ_CAP_CONCURRENT_INSTANCES` is part of the contract.

CI also runs the `builtin-lite` profile under AddressSanitizer and
UndefinedBehaviorSanitizer (`sanitize-asan` / `sanitize-ubsan` presets) plus the
`ym`/`mid`/`bp` conformance fixtures. Note: LeakSanitizer is Linux-only, so
macOS runs those presets with `ASAN_OPTIONS=detect_leaks=0`.

Every release attaches `conformance/<platform>/` JSON reports for every fixture
in `Tests/conformance/manifest.json`. `script/compare-conformance.mjs` compares
native, Apple and Web reports. Expected platform differences are recorded in the
manifest (`thx` shares the ahx fixture; SID RSID ROM tunes are out of scope).

See [apple.md](apple.md), [android.md](android.md), [web.md](web.md) and
[licensing.md](licensing.md) for per-platform setup.
