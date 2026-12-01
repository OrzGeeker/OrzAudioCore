# 已发布：1.6.0

`v1.6.0` 于 2026-12-01 发布（commit `19457b6`），36 个资产，其中 15 个进入
`audio-core-sdk.lock.json`。发布 run：
<https://github.com/OrzGeeker/OrzAudioCore/actions/runs/46654270460>。
OrzMusic 已在 PR #77 升到 1.6.0。

## 这个版本已经攒了什么

| 类别 | 内容 | 验证 |
|---|---|---|
| 能力 | `d00` 子歌枚举（AdPlug 里唯一覆写 `getsubsongs()` 的播放器） | conformance `subsongSelect` 0，`subsongInfo` 带标题/时长 |
| 能力 | conformance 新增 `subsongSelect`，14 个 advertise subsong 的格式全部实测 select(0) | CI `conformance-*` 全绿 |
| 平台 | `macos-x86_64` full + builtin-lite 制品（`macos-15-intel` 真机 runner + 23 格式 conformance） | release job 已就位，**只有打 tag 才会跑** |
| 平台 | `linux-arm64` builtin-lite 制品 | release 矩阵 |
| 平台 | `windows-arm64` builtin-lite 制品（MSYS2 CLANGARM64） | CI `windows-arm64-lite` + release job |
| 平台 | Apple XCFramework 增加通用 `macos-arm64_x86_64` slice（full + lite） | CI `apple-universal-smoke` |
| 平台 | CI 增加 `abi-lite (macos-15-intel)`，Intel 编译/测试每次 PR 都跑 | 已绿 |
| 文档 | `Docs/consumer-matrix.md` 区分 Published / Source / Not supported；`Docs/format-capabilities.md` 由 manifest 生成 | `--check` |
| 测试 | Android AAR JVM 单测 + instrumented JNI 测试（CI `android-aar`） | 模拟器上通过 |
| 测试 | full-profile ASan/UBSan conformance（23 格式） | `full-macos` 已绿 |
| 测试 | full-profile fuzz（23 格式，fork 隔离 + 超时）；首跑抓到 `ConvertV2M` 截断输入越界 | `full-macos` 新增步骤 |
| 修复 | `orzaudio.map` 前缀通配 + JNI 导出断言（ABI 1.1 的 5 个入口曾漏导出） | 导出符号 11 → 16 |
| 修复 | iOS 模拟器 smoke 就绪探测/重试、Web conformance 快进位、SID 峰值容差 | 1.5.0 之后的 PR |

## 发布步骤（与 OrzMusic `Docs/sdk-upgrade.md` 对应）

```bash
git tag -a v1.6.0 -m "OrzAudioCore 1.6.0"
git push origin v1.6.0
# release.yml 跑完 → 下载资产 → OrzMusic 升级：
#   audio-core-sdk.lock.json / clients/apple/Package.swift / android version
#   make check-sdk-docs && swift build && Apple scripts/test.sh + conformance.sh
```

`macos-intel` 首跑修过两处（tag 尚未发布任何资产，修复后重打）：

1. `detect_host` 在 Intel macOS 上给 `x86_64-unknown-darwin-gnu`，vendor 目录里
   自带的老 `config.sub` 不认 4 段 Darwin 三元组 → 改用 `x86_64-apple-darwin`。
2. 合并 x86_64 slice 时找不到 `.cmake-build/macos-x86_64/libOrzAudioCore.a`：该
   发布 preset 是 `ORZ_BUILD_SHARED=ON`（只有 dylib）。改为像
   `apple-universal-smoke` 那样另建一个静态 full core
   （`.cmake-build/macos-x86_64-full`），再和 `Libraries/OrzAudioKit/native/lib*.a` 合并。

发布前确认：

- [ ] `node script/check-release-readiness.mjs` 通过
- [ ] `node script/generate-decoder-manifest.mjs --check` 通过
- [ ] `abi/abi-baseline.json` 未变化（1.6.0 没有 ABI 变动，只有能力位/制品）
- [ ] release 的 `macos-intel` job 首跑成功（Intel 制品此前从未产出过）
- [ ] 客户端（P4-5 / P4-6）完成后再决定是否要求它们升到 1.6.0
