# 性能基线

`orz_benchmark` + `script/benchmark.mjs` 记录每类 decoder 的加载时间、首块延迟、
实时倍速和 seek 延迟。目标只有一个：**在同一个机器上比较趋势**。绝对数字没有意义
（不同 Mac / CI runner 差 2–3 倍很常见），所以报告默认只记录、不阻断。

## 运行

```bash
# 需要带测试目标的构建（presets 默认 ORZ_BUILD_TESTS=ON）
cmake --preset macos-arm64 && cmake --build .cmake-build/macos-arm64

node script/benchmark.mjs \
  --binary .cmake-build/macos-arm64/orz_benchmark \
  --platform macos-arm64 --seconds 10
# → benchmarks/macos-arm64.json（机器可读）+ benchmarks/macos-arm64.md（表格）
```

只看某几个格式：

```bash
node script/benchmark.mjs --binary .cmake-build/macos-arm64/orz_benchmark \
  --formats xm,mod,sid --seconds 5 --out /tmp/orz-bench.json --markdown /tmp/orz-bench.md
```

阈值（明确只用于稳定机器，比如开发者本机或固定专用 runner）：

```bash
node script/benchmark.mjs --binary .cmake-build/macos-arm64/orz_benchmark \
  --baseline benchmarks/macos-arm64.json --fail-on-regression
```

## 指标含义

| 指标 | 定义 | 关注点 |
|---|---|---|
| `createMs` | `orz_decoder_create_memory()` 到返回 | 曲库滚动时切歌的首个可感知延迟；openmpt 初始化约 50ms，sc68 会在 create 时物化 PCM（约 70ms） |
| `firstChunkMs` | 第一次 `render_f32()` 的耗时 | 首播真正出第一块 PCM 的时间；应与 chunk 大小相关，不应随曲长变化 |
| `realtimeFactor` | 渲染的音频秒数 / 墙钟秒数 | 必须 >> 1 才可能实时播放；低于 20x 的格式要在 UI 上谨慎开放快进 seek |
| `seek.ms` | 一次 midpoint seek 的耗时 | 原生 seek 是毫秒级；`fastForward: true` 表示走「重建 + 渲染丢弃」，几十秒的目标可能上百毫秒 |
| `stats` | `orz_decoder_get_stats()` 计数 | 校验测量本身（renderCalls/frames）与客户端上报口径一致 |

## 当前快照（macOS arm64，2026-11-30）

完整表格见 [`../benchmarks/macos-arm64.md`](../benchmarks/macos-arm64.md)。几个要点：

- **最慢的是 `sid`**：约 24x 实时，因此 manifest 里 `fastForwardSeek: false`，客户端不开放进度条；
  SID 的长曲目要靠 `serverDecode` 或接受不可定位。
- `rad/d00/hsc/amd`（AdPlug）约 110–130x、`v2m` 约 119x，同样不快进。
- 模块格式（openmpt）250x 上下，但 **create 约 50–65ms**，是切歌首延迟的主要来源。
- `sc68` 的渲染是内存拷贝（5 万倍），代价前置在 create（物化 180 秒 PCM）。
- `ym`/`bp`/`mid`/`nsf`/`sap` 都在 600x 以上，快进 seek 可用。

## 何时该看这份报告

- 升级 SDK 或第三方 decoder 之后：先跑同一台机器的基准，再决定是否锁定新版本。
- 调整 chunk/缓冲/seek 策略之后：确认没有把某个格式推到实时以下。
- 发布前：把 `benchmarks/<platform>.json` 作为 artifact 与 conformance 报告放在一起。
