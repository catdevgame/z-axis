#!/bin/sh
# Builds the Android runner as a release has it: the build platform/android/build-apk.sh makes the APK players
# install from (RELEASE=1), and the test flavour of the same commit (TEST=1).
#
#   ANDROID_HOME=<sdk> [NINJA_JOBS=<n>] [LLVM=<unpacked android-arm64 LLVM archive>] \
#       platform/android/build-runner.sh <build dir> <FFmpeg prefix> [-D<NAME>=<VALUE> ...]
#
# 1. The configure, from the method's file, platform/android/release-build.cmake (cmake -C: LTO off, the debug panel
#    on, the game modules shared and the recompiler built for the device, the app's flavour, the three games), with
#    what belongs to this machine and this checkout: the newest NDK's toolchain under ANDROID_HOME, <FFmpeg prefix>
#    (platform/android/build-ffmpeg.sh's) and the checkout's bind tables. The -D arguments after are added: the
#    version of another build than the tree's VERSION.txt (-DZX_APP_VERSION=1.5.1: the build a self-update test goes
#    up to), fetched sources to reuse (-DFETCHCONTENT_SOURCE_DIR_<NAME>=<dir>). One that names a value of the
#    method's is refused: a build made another way is not this script's, and tools/checks/release_check.py refuses
#    its APK (the runner says how it was built: its "zx-app-build" line).
# 2. The build: zx-runner (libzx-runner.so) and ps2_recomp, the recompiler the APK carries.
# 3. LLVM given (the unpacked archive third_party/toolchain/llvm.lock pins as archive-android-arm64): the game code's
#    tools staged into <build dir>/game-code-tools (third_party/toolchain/stage_game_code_tools.py --android), the
#    folder build-apk.sh takes as GAME_CODE_TOOLS.
# Then: GAME_CODE_TOOLS=<build dir>/game-code-tools [RELEASE=1 ... | TEST=1] platform/android/build-apk.sh
#       <build dir> <build dir>/_deps/sdl3-src <out> <keystore> [icon]
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
TREE=$(cd "$HERE/../.." && pwd)
[ $# -ge 2 ] || { sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
BUILD=$1
FFMPEG=$2
shift 2
METHOD=$HERE/release-build.cmake
[ -f "$FFMPEG/lib/libavcodec.a" ] || { echo "build-runner: no FFmpeg in $FFMPEG (platform/android/build-ffmpeg.sh makes it)" >&2; exit 1; }
NDK=$ANDROID_HOME/ndk/$(ls "$ANDROID_HOME/ndk" | sort -V | tail -1)
[ -f "$NDK/build/cmake/android.toolchain.cmake" ] || { echo "build-runner: no NDK under $ANDROID_HOME/ndk" >&2; exit 1; }
for ARG in "$@"; do
    case $ARG in
    -D*=*) ;;
    *) echo "build-runner: $ARG: only -D<NAME>=<VALUE> arguments after the FFmpeg prefix" >&2; exit 2 ;;
    esac
    NAME=${ARG#-D}; NAME=${NAME%%=*}; NAME=${NAME%%:*}
    if grep -q "^set($NAME \"" "$METHOD"; then
        echo "build-runner: $NAME is the release's method's (${METHOD#"$TREE"/}): change it there, not in an argument" >&2
        exit 2
    fi
done

cmake -S "$TREE" -B "$BUILD" -G Ninja -C "$METHOD" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DZX_FFMPEG_PREFIX="$FFMPEG" -DZX_BIND_DIR="$TREE/tools/readable/bind" "$@"
# shellcheck disable=SC2086
ninja -C "$BUILD" ${NINJA_JOBS:+-j$NINJA_JOBS} zx-runner ps2_recomp
if [ -n "${LLVM:-}" ]; then
    rm -rf "$BUILD/game-code-tools"
    python3 -I "$TREE/third_party/toolchain/stage_game_code_tools.py" "$BUILD/game-code-tools" --llvm "$LLVM" \
        --recompiler "$(find "$BUILD/recompiler" -name ps2_recomp -type f -perm +111 | head -1)" \
        --sse2neon "$BUILD/_deps/sse2neon-src/sse2neon.h" --tree-games "$TREE" \
        --android "$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf"
fi
echo "build-runner: $BUILD/runtime/libzx-runner.so: $(LC_ALL=C grep -ao 'zx-app-version [0-9A-Za-z.+_-]*' "$BUILD/runtime/libzx-runner.so" | head -1), $(LC_ALL=C grep -ao 'zx-app-build [ -~]*' "$BUILD/runtime/libzx-runner.so" | head -1)"
