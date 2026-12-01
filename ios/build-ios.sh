#!/usr/bin/env bash
# Builds CaligoChaserDX for iOS (arm64, no-JIT ARMv5TE/Thumb interpreter) and packages an unsigned .ipa for Sideloadly / AltStore / Xcode.
set -euo pipefail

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

COMMON_FLAGS="-arch arm64 -isysroot $SDK -miphoneos-version-min=$MIN_IOS -O3 -fno-strict-aliasing"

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

echo "Packaging Payload/CaligoChaserDX.app and CaligoChaserDX-iOS.ipa ..."
rm -rf "$B/Payload" "$B/CaligoChaserDX-iOS.ipa"
APP="$B/Payload/CaligoChaserDX.app"
mkdir -p "$APP"
cp "$B/CaligoChaserDX" "$APP/CaligoChaserDX"
cp "$ROOT/ios/Info.plist" "$APP/Info.plist"
printf "APPL????" > "$APP/PkgInfo"

# Generate neutral DX app icons (180x180 and 120x120) if not provided
python3 - "$APP" <<'PY'
import struct, sys, zlib, os
def make_icon(path, size):
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            # Dark navy background with turquoise/gold diagonal accent
            r, g, b = 10, 22, 44
            if abs(x - y) < size // 10:
                r, g, b = 40, 190, 175
            if x < size // 18 or y < size // 18 or x >= size - size // 18 or y >= size - size // 18:
                r, g, b = 240, 184, 70
            row.extend((r, g, b, 255))
        rows.append(bytes(row))
    raw = b"".join(rows)
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)
make_icon(os.path.join(sys.argv[1], "AppIcon180.png"), 180)
make_icon(os.path.join(sys.argv[1], "AppIcon120.png"), 120)
PY

(cd "$B" && zip -qry "CaligoChaserDX-iOS.ipa" Payload)
ls -lh "$B/CaligoChaserDX-iOS.ipa"
echo "Done! Install $B/CaligoChaserDX-iOS.ipa with Sideloadly."
