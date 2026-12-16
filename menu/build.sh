#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
unset SDKROOT
sdk=$(/usr/bin/xcrun --sdk macosx --show-sdk-path)
out="$PWD/build/DevQ.app/Contents"
mkdir -p "$out/MacOS" "$out/Resources" build/DevQ.iconset
cp menu/Info.plist "$out/Info.plist"
cp tune.py "$out/Resources/tune.py"
/usr/bin/xcrun swiftc -swift-version 5 -target arm64-apple-macosx13.0 -sdk "$sdk" -O -whole-module-optimization menu/*.swift -o "$out/MacOS/DevQ"
"$out/MacOS/DevQ" --icons "$PWD/build/DevQ.iconset"
/usr/bin/iconutil --convert icns --output "$out/Resources/DevQ.icns" build/DevQ.iconset
/usr/bin/codesign --force --sign - "$PWD/build/DevQ.app"
/usr/bin/codesign --verify --strict "$PWD/build/DevQ.app"
