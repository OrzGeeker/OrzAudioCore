# OrzAudioCore SDK

OrzAudioCore 是 OrzMusic 下沉的跨平台解码边界。SDK 只负责格式探测、元数据、subsong/seek 和 PCM 解码；播放设备、队列、HTTP、CAS 与 WAV 缓存仍属于应用层。

## 稳定接口

公共 ABI 位于 `orz_audio_core.h`，当前 ABI 为 **1.1**。所有公共结构都包含 `struct_size` 与 `abi_version`；调用端必须先填写这两个字段。ABI major 不一致时返回 `ORZ_ERROR_ABI_MISMATCH`。

句柄拥有创建后仍需使用的输入字节（包括用 `orz_decoder_create_file_v1` 打开的文件映射），因此调用端在创建返回后即可释放/关闭自己的输入。不同句柄可以并行，同一句柄由调用端串行访问。PCM 输出为 decoder 原生采样率、interleaved float32，SDK 不做隐式重采样。

旧的 `orz_load/orz_render` 和早期 handle API 只作为一个迁移周期的兼容入口。新代码必须使用 `orz_decoder_create_memory` / `orz_decoder_create_file_v1`、`orz_decoder_get_stream_info` 和 `orz_decoder_render_f32`。

### ABI 1.1 新增能力

| 入口 | 说明 |
|---|---|
| `orz_decoder_create_file_v1(path, hint, config, &handle)` | 直接从文件创建（内部 mmap，失败时回退整文件读）。WASM 返回 `ORZ_ERROR_UNSUPPORTED_OPERATION`。 |
| `orz_stream_info.format_id` | 结构尾部追加字段，报告“实际打开用的格式”。`struct_size` 小于追加位置的旧调用端仍可正常工作，SDK 只写调用端声明的范围。 |
| `orz_get_subsong_info(handle, index, &info)` | 子歌元数据：`title` / `duration_seconds` / `ORZ_SUBSONG_FLAG_DEFAULT`。标题指针在句柄下一次调用前有效。 |
| `orz_format_info.group` | 结构尾部追加字段：`modules` / `retro` / `synth` / `standard` / `other`。展示分组只在 manifest 维护，客户端不要再从 `category` 推导。 |
| `orz_decoder_get_stats(handle, &stats)` | 每句柄计数器：`render_calls` / `rendered_frames` / `seek_calls` / `seek_fast_forward_calls` / `subsong_selects` / `end_of_stream_count` / `input_bytes`，供压测与性能基线跨端对比。 |
| `ORZ_CAP_SEEK_FAST_FORWARD` | 表示 `orz_decoder_seek()` 通过“重建解码器 + 渲染丢弃”模拟跳转；`ORZ_CAP_SEEK` 仍表示底层库原生 seek。 |
| `format_hint` 变为提示 | hint 未知或解码失败时自动在 registry 内探测；实际格式写回 `stream_info.format_id`。 |
| `orz_decoder_seek()` 语义 | 目标超过 `duration_seconds` 时钳到末尾并返回 `ORZ_OK`；不支持导航的格式返回 `ORZ_ERROR_UNSUPPORTED_OPERATION`；快进过程可被 `orz_decoder_cancel()` 打断（`ORZ_ERROR_CANCELLED`）。 |

能力位现在完全由 `decoder-manifest.json` 决定（`seek` / `subsong` / `fastForwardSeek`）。`fastForwardSeek: false` 用于 SID、V2M、MIDI、AHX/THX 和 AdPlug：这些格式渲染很慢，快进几十秒不能满足进度条交互，客户端应隐藏定位控件而不是卡住主线程。

子歌索引统一从 0 开始；`ORZ_SUBSONG_FLAG_DEFAULT` 由各 decoder 按文件元数据给出（SAP 的 default song、SC68 的磁盘默认音轨等），不保证是 0。

## 能力与版本

`decoder-manifest.json` 是 decoder ID、版本、分类、profile 和导航能力的单一数据源；
逐格式的能力矩阵由生成器写到 [format-capabilities.md](format-capabilities.md)。修改后运行：

```bash
node script/generate-decoder-manifest.mjs
```

CI 使用 `--check` 阻止提交过期的注册表或 build info。`orz_build_info()` 返回向后兼容 JSON：`sdk`、`version`、`abi`、`profile`、
`fingerprint`、`cacheNamespace`、`formats` 和 `decoders`（id/version）。
`cacheNamespace = orzaudio-<version>-<profile>-<decoderSetHash>`，其中 hash 由
profile 的格式 id 与 `decoder@version` 集合做 SHA-256 得到。升级 SDK、切换
profile 或 decoder 版本变化都会让旧 PCM 缓存自然失效；消费方应把
`cacheNamespace` 写进缓存键。

制品内的 `metadata/build-info.json` 与运行时 JSON 逐字段一致，
`script/verify-artifact.mjs --run-probe` 会在发布前做这项比对。

播放策略不属于 SDK。`directFile/wasmDecode/serverDecode` 由 OrzMusic 根据浏览器能力和性能要求决定。

## 构建与消费

```bash
# 无第三方依赖的 BP/MIDI/YM SDK，并运行 C/C++ consumer 测试
./script/build-sdk.sh builtin-lite

# 当前 macOS 架构的完整 SDK（需要先构建锁定版本的第三方库）
./script/fetch-decoder-sources.sh
./script/build-native-libs.sh --strict
./script/build-sdk.sh "macos-$(uname -m)"

# Swift Package 产品
swift build --product OrzAudioCore

# TypeScript 类型检查
cd SDK/Web && npm run build

# Fuzz（默认是「同一入口 + 确定性变异 + ASan/UBSan」的可移植驱动；
# 有 libFuzzer 运行时（Linux clang）时用 fuzz-libfuzzer 预设做覆盖率引导）
ORZ_FUZZ_ITERS=2000 ./script/fuzz.sh 1
ORZ_FUZZ_LIBFUZZER=1 ORZ_FUZZ_PRESET=fuzz-libfuzzer ./script/fuzz.sh 30

# 性能基线（同一机器上比趋势，见 performance.md）
node script/benchmark.mjs --binary .cmake-build/macos-arm64/orz_benchmark --seconds 10

# Sanitizer 构建（builtin-lite：ym/mid/bp 都是本仓库自己的 C 代码）
cmake --preset sanitize-asan  && cmake --build --preset sanitize-asan
ctest --test-dir .cmake-build/sanitize-asan --output-on-failure
cmake --preset sanitize-ubsan && cmake --build --preset sanitize-ubsan
ctest --test-dir .cmake-build/sanitize-ubsan --output-on-failure
# ThreadSanitizer：同格式双实例交错 + 12 路并行解码（Linux 可靠；较新的 macOS 上
# TSan 运行时在 pthread_join 会 CHECK 失败，属运行时问题）
cmake --preset sanitize-tsan   && cmake --build --preset sanitize-tsan
ctest --test-dir .cmake-build/sanitize-tsan --output-on-failure

# 校验 manifest、npm lockfile、CMake 与发布版本一致性
node script/check-release-readiness.mjs

# 组装可发布的 native SDK tarball、checksum 和 CycloneDX SBOM
./script/package-sdk.sh builtin-lite
```

## 流式封装（OrzAudioCoreStream）

`PCMStream` 把「解码线程 + 有界 ring（默认 2 秒）」打包好，客户端只保留平台音频 sink：

```swift
let stream = try PCMStream.open(contentsOfFile: url.path, format: song.fileFormat)
stream.start()
// AVAudioSourceNode 里只做一次非阻塞读取，拿不到数据就输出静音
let frames = sourceNodeRead { pointer, frames in stream.read(into: pointer, frames: frames) }
// 需要定位时先看能力位，SID/V2M/MIDI/AHX/AdPlug 不提供快进 seek
if stream.info.supportsSeek { try stream.seek(toMilliseconds: ms) }
dispose { stream.close() }
```

- `read(into:frames:)` 不阻塞、不等待解码线程；`underrun` 计数在 `diagnostics` 里。
- `seek` / `selectSubsong` 只入队，由解码线程在两个 chunk 之间应用并清空 ring。
- `pause()` 只停止拉取，ring 里已有的 PCM 保留，`resume()` 立即续播。
- 缓冲区大小、chunk 帧数、idle sleep 与 `close()` 超时都在 `Configuration` 里显式给出。
- 同一个源文件同时用于 SwiftPM 源包（C 模块 `OrzAudioKitCXX`）与 XCFramework 包
  （C 模块 `OrzAudioCore`），随 Apple 制品以 source target 形式发布；Android AAR 里对应的
  实现是 `PcmStream`，Web 对应的是 worker + AudioWorklet ring。
- 三端共同遵守的契约（谁可以阻塞、seek 何时清空 ring、EOS/pause/close 语义、参数表）见
  [streaming.md](streaming.md)；改这一层必须同时更新那张表。

CMake 输出 `OrzAudioCore::OrzAudioCore` target，并可安装公共头文件和 CMake package。Swift 使用 `AudioDecoder`；Web 包使用 `createDecoder()`，负责 WASM 内存和句柄生命周期；Android AAR 使用 `OrzAudioCore.createDecoder()` 与 `PcmStream`。

下游用 schema-v1 lockfile 固定 `version/tag/commit`、每个 profile 的
`cacheNamespace/formats/decoders` 以及各平台资产的 SHA-256；生成与校验见
[lockfile.md](lockfile.md) 和 `script/verify-lockfile.mjs`。

Apple 发布两类制品：`OrzAudioCore-<version>-apple-builtin-lite.xcframework.zip` 是 iOS device/simulator
可直接使用的 dependency-free `builtin-lite` profile；
`OrzAudioCore-<version>-apple-full.xcframework.zip` 是含全部 decoder 的
iOS device/simulator + macOS arm64 静态 XCFramework，带 modulemap、manifest、
build-info、SBOM、licenses 和 checksum，并附生成的 SwiftPM binaryTarget
`Package.swift`。完整构建流程见 [apple.md](apple.md)。

## Fuzz

`Tests/Fuzz/fuzz_decoder.c` 的入口覆盖整条不可信输入路径：probe → create（hint 可错）
→ stream info → render → cancel → subsong → seek（封顶 5 秒/10% 时长）→ stats → reset
→ destroy，单次迭代有上限，不会挂住。

两种构建：

| 预设 | 运行时 | 用途 |
|---|---|---|
| `fuzz` | 内置确定性变异 + ASan/UBSan | 到处可跑（Xcode 的 clang 不带 `libclang_rt.fuzzer`） |
| `fuzz-libfuzzer` | libFuzzer 覆盖率引导 | Linux clang / CI，`-max_total_time` |

种子直接取 `Tests/conformance/fixtures` 里本 profile 的格式（builtin-lite 是 ym/mid/bp）
加一个截断变体，不额外提交音乐文件。CI 的 `fuzz-smoke` 跑 30 秒 libFuzzer；`full-macos` 还会用 ASan/UBSan 重编 full
profile 并对全部 23 个格式跑一遍 conformance（第三方解码器本身不插桩，覆盖的是
适配层与 dispatcher；泄漏检测关闭，因为 vendor 分配很常见）。

## ABI 兼容性报告

`script/abi-report.mjs` 把公共 ABI 固化成可比较的 JSON：头文件里所有 `ORZ_API`
声明（17 个 `orz_*` 函数）加 6 个公共结构的 `sizeof`/`alignof`/字段偏移，并校验每个
声明符号真的在制品里导出。

```bash
# 生成报告 + 人读版
node script/abi-report.mjs --library .cmake-build/builtin-lite/libOrzAudioCore.a \
  --out abi/abi-report.json --markdown abi/abi-report.md

# 与仓库里的基线比对（CI 门禁）
node script/abi-report.mjs --library .cmake-build/builtin-lite/libOrzAudioCore.a \
  --check abi/abi-baseline.json
```

门禁规则：删除符号/字段永远失败；新增符号或追加字段必须先 bump ABI minor；
同一指针宽度下字段偏移和大小不得变化；结构不能变小。基线是
`abi/abi-baseline.json`（生成于 builtin-lite，LP64 平台通用）；WASM（ILP32）
只比对符号与字段顺序，不比对偏移。每个 native 制品的 `metadata/abi-report.json`
会在 `package-sdk.sh` 里一并产出。

## 发布规则

- ABI 破坏性修改：major。
- 新格式、能力或向后兼容字段：minor。
- decoder 修复：patch。
- 每次发布必须附 decoder manifest、build-info、第三方许可证、checksum、
  ABI consumer 结果和逐格式 PCM conformance 报告；`verify-release.mjs` 是发布门禁。
- `package-sdk.sh` 会生成安装树、manifest、license、CycloneDX SBOM、tarball 和 SHA-256 checksum，作为后续 release job 的唯一输入。
- Apple release job 必须以 `--strict` 构建第三方库并通过 full macOS C consumer；任何 decoder archive 缺失都会阻止发布。
- `check-release-readiness.mjs` 必须在 CI 与 tag release 中通过；带 `-` 的版本发布为 prerelease，稳定语义版本自动发布为 latest release。
- OrzMusic 固定依赖 SDK 版本；升级后旧缓存因 fingerprint 变化自动失效，可通过依赖版本直接回滚。
