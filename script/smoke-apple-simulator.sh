#!/usr/bin/env bash
# iOS simulator consumption smoke: link a Swift executable against the
# xcframework's simulator slice and run it on a booted simulator with simctl.
#
# Usage: smoke-apple-simulator.sh [OrzAudioCore.xcframework] [--device <name>]
#
# Unlike smoke-apple.sh (macOS slice, SwiftPM), this exercises the modulemap,
# headers and static link path exactly as an iOS app would, and proves the code
# actually runs on the simulator runtime (not just compiles).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
XCFRAMEWORK="$ROOT/.cmake-build/xcframework/OrzAudioCore.xcframework"
DEVICE=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --device) DEVICE="$2"; shift 2 ;;
    -*) echo "Unknown argument: $1" >&2; exit 2 ;;
    *) XCFRAMEWORK="$1"; shift ;;
  esac
done
[[ -d "$XCFRAMEWORK" ]] || { echo "missing xcframework: $XCFRAMEWORK" >&2; exit 2; }
[[ "$(uname -s)" == "Darwin" ]] || { echo "smoke-apple-simulator.sh requires macOS" >&2; exit 2; }

SLICE="$XCFRAMEWORK/ios-arm64_x86_64-simulator"
[[ -d "$SLICE" ]] || SLICE="$(find "$XCFRAMEWORK" -maxdepth 1 -type d -name '*simulator*' | head -1)"
[[ -d "$SLICE" ]] || { echo "xcframework has no simulator slice: $XCFRAMEWORK" >&2; exit 2; }

TMP="$(mktemp -d "${TMPDIR:-/tmp}/orz-ios-smoke.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/main.swift" <<'SWIFT'
import OrzAudioCore

// ABI must negotiate, and the builtin profile must expose its formats.
let abi = orz_abi_version()
precondition(abi >> 16 == 1, "unexpected ABI major \(abi >> 16)")
let formats = orz_get_format_count()
precondition(formats >= 1, "binary exposes no formats")

// Decode a minimal MIDI file end-to-end: create → stream info → render → destroy.
let midi: [UInt8] = [
    0x4D, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
    0x4D, 0x54, 0x72, 0x6B, 0, 0, 0, 15,
    0, 0xC0, 0,
    0, 0x90, 60, 100,
    96, 0x80, 60, 0,
    0, 0xFF, 0x2F, 0,
]
var handle: OpaquePointer?
let status = midi.withUnsafeBufferPointer { buffer in
    orz_decoder_create_memory(buffer.baseAddress, buffer.count, "mid", nil, &handle)
}
precondition(status == ORZ_OK && handle != nil, "create failed with \(status)")

var info = orz_stream_info()
info.struct_size = UInt32(MemoryLayout<orz_stream_info>.size)
info.abi_version = orz_abi_version()
precondition(orz_decoder_get_stream_info(handle, &info) == ORZ_OK, "stream info failed")
precondition(info.sample_rate > 0 && info.channels > 0, "decoder reported an empty stream")

var pcm = [Float](repeating: 0, count: 512 * Int(info.channels))
var rendered: UInt32 = 0
precondition(orz_decoder_render_f32(handle, &pcm, 512, &rendered) == ORZ_OK, "render failed")
precondition(rendered > 0 && pcm.contains(where: { $0 != 0 }), "render produced silence")

var stats = orz_decoder_stats()
stats.struct_size = UInt32(MemoryLayout<orz_decoder_stats>.size)
stats.abi_version = orz_abi_version()
precondition(orz_decoder_get_stats(handle, &stats) == ORZ_OK && stats.rendered_frames == UInt64(rendered),
             "stats mismatch")

orz_decoder_destroy_v1(handle)
print("OrzAudioCore iOS simulator smoke: ABI \(abi >> 16).\(abi & 0xffff), \(formats) formats, " +
      "\(info.sample_rate) Hz x\(info.channels), rendered \(rendered) frames")
SWIFT

SDK="$(xcrun --sdk iphonesimulator --show-sdk-path)"
TARGET="arm64-apple-ios16.0-simulator"
xcrun --sdk iphonesimulator swiftc \
    -target "$TARGET" -sdk "$SDK" -O \
    -I "$SLICE/Headers" \
    "$TMP/main.swift" "$SLICE/libOrzAudioCore.a" \
    -lz -lc++ -o "$TMP/orz-ios-smoke"

# Second binary: the shipping streaming wrapper (compiled together with the C
# module, exactly like the XCFramework package does) must also build and run.
mkdir -p "$TMP/stream"
# Top-level code needs to live in `main.swift` when several files are compiled.
cat > "$TMP/stream/main.swift" <<'SWIFT'
import Foundation

let midi: [UInt8] = [
    0x4D, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
    0x4D, 0x54, 0x72, 0x6B, 0, 0, 0, 15,
    0, 0xC0, 0,
    0, 0x90, 60, 100,
    96, 0x80, 60, 0,
    0, 0xFF, 0x2F, 0,
]
let stream = try PCMStream.open(data: Data(midi), format: "mid",
                                configuration: .init(chunkFrames: 512, bufferSeconds: 0.5))
defer { stream.close() }
precondition(stream.info.formatID == "mid")
stream.start()
var buffer = [Float](repeating: 0, count: 512 * stream.info.channels)
var frames = 0
let deadline = Date().addingTimeInterval(2)
while Date() < deadline {
    frames = buffer.withUnsafeMutableBufferPointer { pointer in
        guard let base = pointer.baseAddress else { return 0 }
        return stream.read(into: base, frames: 512)
    }
    if frames > 0 { break }
    if stream.isEnded { break }
    Thread.sleep(forTimeInterval: 0.005)
}
precondition(frames > 0, "stream produced no PCM")
precondition(stream.diagnostics.decodedFrames > 0, "no decode counters")
print("OrzAudioCore iOS simulator stream smoke: \(frames) frames, " +
      "buffered \(stream.bufferedFrames), underruns \(stream.diagnostics.underrunCount)")
SWIFT

xcrun --sdk iphonesimulator swiftc \
    -target "$TARGET" -sdk "$SDK" -O \
    -I "$SLICE/Headers" \
    "$ROOT/Sources/OrzAudioCoreStream/PCMStream.swift" "$TMP/stream/main.swift" \
    "$SLICE/libOrzAudioCore.a" -lz -lc++ -o "$TMP/orz-ios-stream-smoke"

if [[ -z "$DEVICE" ]]; then
    DEVICE="$(xcrun simctl list devices available | sed -n 's/^ *iPhone[^(]*(\([0-9A-F-]\{36\}\)) (Booted).*/\1/p' | head -1 | tr -d '[:space:]')"
fi
if [[ -z "$DEVICE" ]]; then
    DEVICE="$(xcrun simctl list devices available | sed -n 's/^ *iPhone[^(]*(\([0-9A-F-]\{36\}\)) (Shutdown).*/\1/p' | head -1 | tr -d '[:space:]')"
fi
[[ -n "$DEVICE" ]] || { echo "no iPhone simulator available" >&2; exit 2; }

# A "Booted" entry does not mean the service hub is ready: on the CI runner
# `simctl spawn` can fail with "device is not booted" / "failed to bless service
# hub" for a while after boot. Poll with a cheap spawn probe instead of trusting
# the state string, and reboot once if it stays unusable.
ensure_booted() {
    local deadline=$((SECONDS + 180))
    while (( SECONDS < deadline )); do
        xcrun simctl bootstatus "$DEVICE" -b >/dev/null 2>&1 || true
        # `getenv` needs a live device and is much cheaper than spawning.
        if xcrun simctl getenv "$DEVICE" HOME >/dev/null 2>&1; then
            return 0
        fi
        sleep 5
    done
    return 1
}

spawn_binary() {
    local binary="$1"
    if ! ensure_booted; then
        echo "simulator $DEVICE never became usable" >&2
        return 1
    fi
    if xcrun simctl spawn "$DEVICE" "$binary"; then
        return 0
    fi
    echo "spawn failed for $(basename "$binary"); rebooting $DEVICE and retrying" >&2
    xcrun simctl shutdown "$DEVICE" >/dev/null 2>&1 || true
    xcrun simctl boot "$DEVICE" >/dev/null 2>&1 || true
    ensure_booted || return 1
    xcrun simctl spawn "$DEVICE" "$binary"
}

spawn_binary "$TMP/orz-ios-smoke"
spawn_binary "$TMP/orz-ios-stream-smoke"
