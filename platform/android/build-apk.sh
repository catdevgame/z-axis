#!/bin/sh
# Makes the Android APK from a cross-built libzx-runner.so, with the SDK's
# build tools alone: no Gradle, and nothing here is game data.
#
#   ANDROID_HOME=<sdk> JAVA_HOME=<jdk 17> [TEST=1] [APP_ID=<id>] [APP_LABEL=<name>] [EXTRA_LIBS="<file>..."] \
#       [GAME_CODE_TOOLS=<folder>] [APP_VERSION=<x.y.z>] [RELEASE=1 KS_PASS=<apksigner form> KS_ALIAS=<alias>] \
#       platform/android/build-apk.sh <build dir> <SDL3 source dir> <out.apk | out folder> [keystore] [icon]
#
# An out folder (one that exists) gets the APK named as the release's asset is (README.md "The release's files":
# <name>-<version>-<platform>-<arch>.<ext>): Z-Axis-Collection-<version>-android-arm64.apk, the test flavour's
# Z-Axis-Test-<version>-android-arm64.apk (APP_LABEL's name, spaces as -).
#
# APP_ID is the application id (the manifest's io.github.catdevgame.zaxiscollection
# by default; the classes keep their package): another id is another app, with
# its own files folder. TEST=1 is the test flavour: the id ...zaxiscollection.test
# and the label "Z-Axis Test" (unless APP_ID or APP_LABEL say otherwise), so it
# installs beside the player's app, with its own data, and is updated in place;
# it is debuggable, so adb's run-as reaches its internal storage (the unpacked
# tools, the game code). EXTRA_LIBS are more files for the native library
# folder (lib<name>.so each), the one app folder Android lets a program run from.
# GAME_CODE_TOOLS is the app's tools for making each game's code on the device (stage_game_code_tools.py --android):
# its native/ programs go in that folder, the rest in assets/game-code-tools with its list, files.txt (its first line
# the folder's key: android_app.cpp unpacks it again when the key changes). APP_VERSION is the version the system
# shows (versionName; versionCode x*10000 + y*100 + z), and the one the app shows on its menu: the native library
# must carry it (its string "zx-app-version <x.y.z>", collection/app.cpp: the tree's VERSION.txt unless the build was
# configured with another -DZX_APP_VERSION), else no APK is made. Without APP_VERSION it is the native library's.
#
# RELEASE=1: the APK for players: the tree's version (VERSION.txt; APP_VERSION may only repeat it), signed with the given
# keystore (which must exist; KS_PASS is apksigner's --ks-pass, e.g. file:<path>, KS_ALIAS its key's alias), with no
# profileable element (adb shell cannot profile it).
#
# The build a release's APK is made from is platform/android/build-runner.sh's: configured from the method's file,
# platform/android/release-build.cmake (LTO off, the debug panel on for the Gamepad Test, the game modules made on the
# device, the three games), and saying so in the library ("zx-app-build ..."). A RELEASE=1 or TEST=1 APK is checked
# at the end (tools/checks/release_check.py), which refuses a library built another way: no such APK is left in <out>.
#
# The keystore is made on first use (a debug key: the APK is for your own
# device). The APK is not committed, nor is the icon: [icon] is a square PNG,
# the Mac app's baseline/icon/square.png (game art, in no commit), resized here;
# without it the APK has the system's plain icon.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
BUILD=$1
SDL=$2
OUT=$3
KEY=${4:-$BUILD/android-debug.keystore}
ICON=${5:-}
SO=$BUILD/runtime/libzx-runner.so
TOOLS=$(ls -d "$ANDROID_HOME"/build-tools/* | sort -V | tail -1)
JAR=$(ls -d "$ANDROID_HOME"/platforms/android-* | sort -V | tail -1)/android.jar
STAGE=$BUILD/apk
JAVAC=$JAVA_HOME/bin/javac

[ -f "$SO" ] || { echo "no $SO" >&2; exit 1; }
TREE_VERSION=$(head -1 "$HERE/../../VERSION.txt")
if [ -n "${RELEASE:-}" ]; then
    APP_VERSION=${APP_VERSION:-$TREE_VERSION}
    [ "$APP_VERSION" = "$TREE_VERSION" ] || { echo "RELEASE: APP_VERSION $APP_VERSION is not the tree's VERSION.txt $TREE_VERSION" >&2; exit 1; }
fi
APP_VERSION=${APP_VERSION:-$(LC_ALL=C grep -ao 'zx-app-version [0-9A-Za-z.+_-]*' "$SO" | head -1 | cut -d' ' -f2)}
if ! LC_ALL=C grep -aq "zx-app-version $APP_VERSION" "$SO"; then
    echo "$SO is not version $APP_VERSION (its menu would say otherwise): configure the build with -DZX_APP_VERSION=$APP_VERSION" >&2
    exit 1
fi
if ! echo "$APP_VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$'; then
    [ -z "${RELEASE:-}" ] || { echo "RELEASE: $APP_VERSION is not a version x.y.z" >&2; exit 1; }
    echo "build-apk: $SO is version \"$APP_VERSION\", not x.y.z: the manifest keeps versionName 1.0" >&2
    APP_VERSION=
fi
if [ -n "${TEST:-}" ]; then
    APP_ID=${APP_ID:-io.github.catdevgame.zaxiscollection.test}
    APP_LABEL=${APP_LABEL:-Z-Axis Test}
fi
if [ -d "$OUT" ]; then
    [ -n "$APP_VERSION" ] || { echo "build-apk: an out folder names the APK by its version, and $SO has none x.y.z" >&2; exit 1; }
    OUT=$OUT/$(printf '%s' "${APP_LABEL:-Z-Axis Collection}" | tr ' ' '-')-$APP_VERSION-android-arm64.apk
fi
rm -rf "$STAGE"
mkdir -p "$STAGE/classes" "$STAGE/lib/arm64-v8a"

"$JAVAC" -nowarn -Xlint:none -source 8 -target 8 -cp "$JAR" -d "$STAGE/classes" \
    "$SDL"/android-project/app/src/main/java/org/libsdl/app/*.java \
    $(find "$HERE/src" -name '*.java')
"$TOOLS/d8" --release --min-api 33 --lib "$JAR" --output "$STAGE" $(find "$STAGE/classes" -name '*.class')

cp "$HERE/AndroidManifest.xml" "$STAGE/AndroidManifest.xml"
COMPILED=
if [ -n "$ICON" ]; then
    # The Mac app's icon (Resources/AppIcon.icns) does too: its largest picture.
    case $ICON in
    *.icns)
        sips -s format png "$ICON" --out "$STAGE/icon-source.png" >/dev/null
        ICON=$STAGE/icon-source.png
        ;;
    esac
    # An adaptive icon: launchers show the middle 72 of its 108 dp and round
    # it off, so the picture goes in the middle 66 dp over its own corner colour.
    sips -c 4 4 --cropOffset 2 2 -s format bmp "$ICON" --out "$STAGE/corner.bmp" >/dev/null
    BACK=$(tail -c 3 "$STAGE/corner.bmp" | od -An -tx1 | awk '{print toupper($3 $2 $1)}')
    RES=$STAGE/res
    mkdir -p "$RES/mipmap-xxxhdpi" "$RES/mipmap-anydpi-v26" "$RES/values"
    sips -s format png -z 264 264 "$ICON" --out "$STAGE/icon.png" >/dev/null
    sips -p 432 432 --padColor "$BACK" "$STAGE/icon.png" --out "$RES/mipmap-xxxhdpi/icon_picture.png" >/dev/null 2>&1
    echo "<resources><color name=\"icon_back\">#$BACK</color></resources>" >"$RES/values/icon.xml"
    cat >"$RES/mipmap-anydpi-v26/icon.xml" <<'ADAPTIVE'
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@color/icon_back" />
    <foreground android:drawable="@mipmap/icon_picture" />
</adaptive-icon>
ADAPTIVE
    "$TOOLS/aapt2" compile -o "$STAGE/res.zip" --dir "$RES"
    COMPILED=$STAGE/res.zip
    sed -i '' 's/<application$/& android:icon="@mipmap\/icon"/' "$STAGE/AndroidManifest.xml"
fi
if [ -n "${TEST:-}" ]; then
    [ -z "${RELEASE:-}" ] || { echo "TEST and RELEASE: a test build is never a release" >&2; exit 1; }
    sed -i '' 's/<application/& android:debuggable="true"/' "$STAGE/AndroidManifest.xml"
fi
if [ -n "${RELEASE:-}" ]; then
    sed -i '' '/<!-- Lets adb shell/d; /<profileable /d' "$STAGE/AndroidManifest.xml"
    ! grep -q 'profileable\|debuggable' "$STAGE/AndroidManifest.xml" || { echo "RELEASE: the manifest is still debuggable or profileable" >&2; exit 1; }
fi
if [ -n "${APP_VERSION:-}" ]; then
    CODE=$(echo "$APP_VERSION" | awk -F. '{ print $1 * 10000 + $2 * 100 + $3 }')
    sed -i '' "s|android:versionCode=\"1\"|android:versionCode=\"$CODE\"|; s|android:versionName=\"1.0\"|android:versionName=\"$APP_VERSION\"|" \
        "$STAGE/AndroidManifest.xml"
fi
if [ -n "${APP_LABEL:-}" ]; then
    sed -i '' "s|android:label=\"Z-Axis Collection\"|android:label=\"$APP_LABEL\"|g" "$STAGE/AndroidManifest.xml"
fi
RENAME=
[ -n "${APP_ID:-}" ] && RENAME="--rename-manifest-package $APP_ID"
"$TOOLS/aapt2" link -o "$STAGE/base.apk" -I "$JAR" --manifest "$STAGE/AndroidManifest.xml" \
    --min-sdk-version 33 --target-sdk-version 33 $RENAME $COMPILED
cp "$SO" "$STAGE/lib/arm64-v8a/"
EXTRA=
for LIB in ${EXTRA_LIBS:-}; do
    case $(basename "$LIB") in
    lib*.so) ;;
    *) echo "$LIB: the native library folder takes lib<name>.so files only" >&2; exit 1 ;;
    esac
    cp "$LIB" "$STAGE/lib/arm64-v8a/"
    EXTRA="$EXTRA lib/arm64-v8a/$(basename "$LIB")"
done
TOOLS_ASSETS=
if [ -n "${GAME_CODE_TOOLS:-}" ]; then
    [ -f "$GAME_CODE_TOOLS/sdk/key.txt" ] && [ -d "$GAME_CODE_TOOLS/native" ] ||
        { echo "$GAME_CODE_TOOLS: not an Android game-code-tools folder (stage_game_code_tools.py --android)" >&2; exit 1; }
    for LIB in "$GAME_CODE_TOOLS"/native/lib*.so; do
        cp "$LIB" "$STAGE/lib/arm64-v8a/"
        EXTRA="$EXTRA lib/arm64-v8a/$(basename "$LIB")"
    done
    mkdir -p "$STAGE/assets/game-code-tools"
    (cd "$GAME_CODE_TOOLS" && find . -type f ! -path './native/*' | sed 's|^\./||' | LC_ALL=C sort) >"$STAGE/tools-files.txt"
    KEY_LINE="key $(cd "$GAME_CODE_TOOLS" && tr '\n' '\0' <"$STAGE/tools-files.txt" | xargs -0 shasum -a 256 | shasum -a 256 | cut -c1-16)"
    (cd "$GAME_CODE_TOOLS" && tr '\n' '\0' <"$STAGE/tools-files.txt" | xargs -0 tar -cf -) | tar -xf - -C "$STAGE/assets/game-code-tools"
    { echo "$KEY_LINE"; cat "$STAGE/tools-files.txt"; } >"$STAGE/assets/game-code-tools/files.txt"
    TOOLS_ASSETS=assets/game-code-tools
fi
"$ANDROID_HOME/ndk/$(ls "$ANDROID_HOME/ndk" | sort -V | tail -1)/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip" \
    --strip-debug "$STAGE/lib/arm64-v8a/libzx-runner.so"
# The app's own font (collection/resources/fonts: Michroma, OFL 1.1, the TTF unchanged with its licence) as assets: the
# menu reads assets/fonts/Michroma-Regular.ttf through SDL before Aggressive Inline's disc is set up.
mkdir -p "$STAGE/assets/fonts"
cp "$HERE/../../collection/resources/fonts/Michroma-Regular.ttf" "$HERE/../../collection/resources/fonts/Michroma-OFL.txt" "$STAGE/assets/fonts/"
# The licences (the tree's LICENSE and NOTICE; FFMPEG-LICENSE.txt, FFmpeg's own COPYING.LGPLv2.1, third_party/licenses)
# as assets, as every package carries them.
cp "$HERE/../../LICENSE" "$HERE/../../NOTICE" "$STAGE/assets/"
cp "$HERE/../../third_party/licenses/FFmpeg-LGPL-2.1.txt" "$STAGE/assets/FFMPEG-LICENSE.txt"
# (a player's download packed hard; a developer's quickly)
LEVEL=-1
[ -n "${RELEASE:-}" ] && LEVEL=-9
(cd "$STAGE" && zip -q $LEVEL base.apk classes.dex lib/arm64-v8a/libzx-runner.so assets/fonts/Michroma-Regular.ttf \
    assets/fonts/Michroma-OFL.txt assets/LICENSE assets/NOTICE assets/FFMPEG-LICENSE.txt $EXTRA && { [ -z "$TOOLS_ASSETS" ] || zip -q -r $LEVEL base.apk "$TOOLS_ASSETS"; })
"$TOOLS/zipalign" -f 4 "$STAGE/base.apk" "$STAGE/aligned.apk"

if [ -n "${RELEASE:-}" ]; then
    [ -f "$KEY" ] && [ -n "${KS_PASS:-}" ] || { echo "RELEASE: give the release keystore and KS_PASS" >&2; exit 1; }
    "$TOOLS/apksigner" sign --ks "$KEY" --ks-pass "$KS_PASS" ${KS_ALIAS:+--ks-key-alias "$KS_ALIAS"} \
        --out "$OUT" "$STAGE/aligned.apk"
else
    if [ ! -f "$KEY" ]; then
        "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$KEY" -storepass android -keypass android \
            -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Aggressive Inline Debug"
    fi
    "$TOOLS/apksigner" sign --ks "$KEY" --ks-pass pass:android --key-pass pass:android \
        --out "$OUT" "$STAGE/aligned.apk"
fi
ls -l "$OUT"
# The release APK and the test one, checked as release.sh checks them, now: one that can be refused is never installed,
# tested or released (tools/checks/release_check.py; the test flavour by its own id and key, the rest the same).
CHECK=
[ -n "${RELEASE:-}" ] && CHECK=--apk
[ -n "${TEST:-}" ] && [ -n "${APP_VERSION:-}" ] && CHECK="--test-apk --apk"
if [ -n "$CHECK" ]; then
    # shellcheck disable=SC2086
    python3 -I "$HERE/../../tools/checks/release_check.py" $CHECK "$OUT" --version "$APP_VERSION" \
        --tree "$HERE/../.." --build-path "$BUILD" || { rm -f "$OUT"; echo "build-apk: release-check refuses $OUT (above): removed" >&2; exit 1; }
fi
