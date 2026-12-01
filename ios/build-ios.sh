#!/usr/bin/env bash
# Builds CaligoChaserDX for iOS (arm64, no-JIT ARMv5TE/Thumb interpreter) and packages an unsigned .ipa for Sideloadly / AltStore / Xcode.
# Usage: ./ios/build-ios.sh [--icon-from-apk /path/to/CaligoChaser.apk]
set -euo pipefail

ICON_APK=""
while [ $# -gt 0 ]; do
    case "$1" in
        --icon-from-apk) ICON_APK="${2:-}"; shift 2 ;;
        *) echo "Usage: $0 [--icon-from-apk /path/to/CaligoChaser.apk]" >&2; exit 1 ;;
    esac
done

cd "$(dirname "$0")/.."
ROOT="$PWD"
T="$ROOT/third_party"
B="$ROOT/build-ios"
MIN_IOS="14.0"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CC="$(xcrun --sdk iphoneos --find clang)"
CXX="$(xcrun --sdk iphoneos --find clang++)"
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

mkdir -p "$T" "$B"

cd "$T"
[ -d stb ] || git clone --depth 1 https://github.com/nothings/stb.git
[ -d SDL2-2.30.9 ] || { curl -fL -o sdl.tgz https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz && tar xf sdl.tgz && rm sdl.tgz; }
[ -d miniz ] || { curl -fL -o miniz.zip https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip && unzip -q miniz.zip -d miniz && rm miniz.zip; }

echo "Building SDL2 static library for iOS arm64 (SDK: $SDK) ..."
cmake -S "$T/SDL2-2.30.9" -B "$T/SDL2-2.30.9/build-ios" -G Ninja \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$SDK" \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_IOS" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSDL_SHARED=OFF \
    -DSDL_STATIC=ON \
    -DSDL_TEST=OFF \
    -DSDL_METAL=ON \
    -DSDL_OPENGLES=OFF \
    -DSDL_HIDAPI=OFF \
    -DSDL_CCACHE=OFF \
    >/dev/null
cmake --build "$T/SDL2-2.30.9/build-ios" -j"$JOBS"

COMMON_FLAGS="-arch arm64 -isysroot $SDK -miphoneos-version-min=$MIN_IOS -O3 -flto=thin -fno-strict-aliasing"

echo "Compiling stb_vorbis, miniz, ios_bridge, and CaligoChaserDX ..."
$CC $COMMON_FLAGS -c "$T/stb/stb_vorbis.c" -o "$B/stb_vorbis.o"
$CC $COMMON_FLAGS -c "$T/miniz/miniz.c" -o "$B/miniz.o"
$CXX $COMMON_FLAGS -std=c++20 -fobjc-arc -c "$ROOT/ios/ios_bridge.mm" -o "$B/ios_bridge.o"
$CXX $COMMON_FLAGS -std=c++20 -Wno-everything -DCC_IOS -DCC_INTERP \
    -I"$ROOT/src" -I"$T/miniz" -I"$T/stb" \
    -I"$T/SDL2-2.30.9/include" -I"$T/SDL2-2.30.9/build-ios/include" -I"$T/SDL2-2.30.9/build-ios/include-config-release" \
    -c "$ROOT/src/main.cpp" -o "$B/main.o"

echo "Linking CaligoChaserDX (iOS arm64) ..."
$CXX $COMMON_FLAGS \
    "$B/main.o" "$B/ios_bridge.o" "$B/stb_vorbis.o" "$B/miniz.o" \
    "$T/SDL2-2.30.9/build-ios/libSDL2main.a" \
    "$T/SDL2-2.30.9/build-ios/libSDL2.a" \
    -framework Foundation -framework UIKit -framework QuartzCore -framework Metal \
    -framework CoreGraphics -framework CoreMotion -framework CoreHaptics \
    -framework AudioToolbox -framework AVFoundation -framework CoreAudio \
    -framework GameController -framework CoreBluetooth \
    -Wl,-dead_strip \
    -o "$B/CaligoChaserDX"

# SDL2 2.30.9 uses the UIApplicationDelegate lifecycle (no UIScene). Binaries stamped with SDK >= 27.0
# trigger a fatal SIGTRAP in iOS 27's UIKitCore (_UIApplicationEvaluateRuntimeIssueForNoSceneLifecycleAdoption).
# Stamp LC_BUILD_VERSION sdk=18.5 so iOS 27+ runs the app in UIApplicationDelegate compatibility mode.
xcrun vtool -set-build-version ios "$MIN_IOS" 18.5 -replace -output "$B/CaligoChaserDX" "$B/CaligoChaserDX"

echo "Packaging Payload/CaligoChaserDX.app and CaligoChaserDX-iOS.ipa ..."
rm -rf "$B/Payload" "$B/CaligoChaserDX-iOS.ipa"
APP="$B/Payload/CaligoChaserDX.app"
mkdir -p "$APP"
cp "$B/CaligoChaserDX" "$APP/CaligoChaserDX"
cp "$ROOT/ios/Info.plist" "$APP/Info.plist"
printf "APPL????" > "$APP/PkgInfo"

# Prepare iOS AppIcons (opaque PNGs: 180x180, 120x120, 152x152)
# Uses the repo's neutral CC icon by default, or the tinted game icon when --icon-from-apk is passed.
ICON_SRC="$ROOT/packaging/linux/caligochaserdx.png"
if [ -n "$ICON_APK" ]; then
    echo "Extracting icon from APK: $ICON_APK"
    unzip -p "$ICON_APK" res/drawable-hdpi/icon.png > "$B/apk_icon.png"
    ICON_SRC="$B/apk_icon.png"
fi
sips -z 180 180 -s format png "$ICON_SRC" --out "$APP/AppIcon60x60@3x.png" >/dev/null
sips -z 120 120 -s format png "$ICON_SRC" --out "$APP/AppIcon60x60@2x.png" >/dev/null
sips -z 152 152 -s format png "$ICON_SRC" --out "$APP/AppIcon76x76@2x.png" >/dev/null

(cd "$B" && zip -qry "CaligoChaserDX-iOS.ipa" Payload)
ls -lh "$B/CaligoChaserDX-iOS.ipa"
echo "Done! Install $B/CaligoChaserDX-iOS.ipa with Sideloadly."
