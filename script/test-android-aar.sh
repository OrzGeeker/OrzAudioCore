#!/usr/bin/env bash
# Build the x86_64 core + AAR JNI bridge and run the AAR test suites.
#
# Usage: script/test-android-aar.sh [gradle args...]
#   ORZ_AAR_TEST_ABI            abi to build (default x86_64, the emulator ABI)
#   ORZ_AAR_TEST_SKIP_GRADLE=1  only build the native bridge
#   ORZ_AAR_TEST_SKIP_CONNECTED=1  run JVM tests only (no emulator)
#
# The AAR does not build native code itself (it ships prebuilt jniLibs), so this
# script produces the x86_64 `liborzaudio.so` the instrumented tests need.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ABI="${ORZ_AAR_TEST_ABI:-x86_64}"
API_LEVEL="${ORZ_ANDROID_API:-29}"
JOBS="${JOBS:-$(sysctl -n hw.logicalcpu 2>/dev/null || nproc)}"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-${ANDROID_NDK:-}}}"
[[ -f "$NDK/build/cmake/android.toolchain.cmake" ]] || {
  echo "ANDROID_NDK_HOME must point at an Android NDK (r27+)" >&2; exit 2;
}

"$ROOT/script/build-android.sh" --abi "$ABI"

# The JNI bridge statically links the *packaged* core (our code + every decoder
# archive merged); the bare build tree archive only has our translation units.
VERSION="$(node -p "require('$ROOT/decoder-manifest.json').sdkVersion")"
STAGE="$ROOT/.cmake-build/aar-test-sdk"
rm -rf "$STAGE"
"$ROOT/script/package-android-sdk.sh" "$STAGE" >/dev/null

# Every Kotlin `external fun` must be exported by the version script; a missing
# entry only shows up as UnsatisfiedLinkError on a device.
verify_jni_exports() {
    local so="$1"
    local kotlin="$ROOT/SDK/Android/audio-core/src/main/java/com/orzgeeker/audiocore/OrzAudioCore.kt"
    local declared exported missing=""
    declared="$(grep -o 'external fun [A-Za-z0-9_]*' "$kotlin" | awk '{print $3}' | sort -u)"
    exported="$(nm -D --defined-only "$so" | awk '{print $3}' | sed 's/.*OrzAudioCore_//; s/@.*//' | sort -u)"
    for name in $declared; do
        grep -qx "$name" <<<"$exported" || missing="$missing $name"
    done
    if [[ -n "$missing" ]]; then
        echo "liborzaudio.so is missing JNI exports:$missing" >&2
        return 1
    fi
}

CORE="$STAGE/OrzAudioCore-$VERSION-android-full/android/$ABI/libOrzAudioCore.a"
INCLUDE="$STAGE/OrzAudioCore-$VERSION-android-full/native/include"
[[ -f "$CORE" ]] || { echo "missing packaged core archive for $ABI" >&2; exit 2; }

BUILD="$ROOT/.cmake-build/aar-jni-$ABI"
cmake -S "$ROOT/SDK/Android/audio-core/src/main/cpp" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM="android-$API_LEVEL" \
  -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DORZ_PREBUILT_CORE="$CORE" \
  -DORZ_PREBUILT_INCLUDE="$INCLUDE"
cmake --build "$BUILD" -j "$JOBS"

DEST="$ROOT/SDK/Android/audio-core/src/main/jniLibs/$ABI"
mkdir -p "$DEST"
cp "$BUILD/liborzaudio.so" "$DEST/"
verify_jni_exports "$DEST/liborzaudio.so"

if [[ "${ORZ_AAR_TEST_SKIP_GRADLE:-0}" == "1" ]]; then
  echo "built $DEST/liborzaudio.so ($ABI)"
  exit 0
fi

cd "$ROOT/SDK/Android"
./gradlew --no-daemon :audio-core:testDebugUnitTest "$@"
if [[ "${ORZ_AAR_TEST_SKIP_CONNECTED:-0}" != "1" ]]; then
  ./gradlew --no-daemon :audio-core:connectedDebugAndroidTest
fi
