#!/bin/bash
# Builds AirProc.app (universal: Apple silicon and Intel, macOS 11 or later).
#
#   packaging/mac/build-app.sh <work folder> <ffmpeg binary> [commit]
#
# The work folder must be outside iCloud-synced folders.  The result is
# <work folder>/AirProc.app, unsigned: sign_and_notarize.sh does the rest.
# Needs Xcode's command-line tools, CMake and rsvg-convert (for the icon).
set -euo pipefail
work="$1"; ffmpeg="$2"; commit="${3:-}"
here="$(cd "$(dirname "$0")" && pwd)"
top="$(cd "$here/../.." && pwd)"
ver="$(sed -nE 's/^#define AIRPROC_VERSION "([^"]+)".*/\1/p' "$top/app/version.h")"
mkdir -p "$work"
cmake -S "$top" -B "$work/build" -DCMAKE_BUILD_TYPE=Release "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
      -DAIRPROC_WEB_DIR=web ${commit:+-DAIRPROC_COMMIT=$commit} > "$work/cmake.log"
cmake --build "$work/build" --parallel > "$work/build.log" 2>&1 || { tail -30 "$work/build.log"; exit 1; }
"$work/build/airproc_selftest" | tail -1

app="$work/AirProc.app"
[ ! -e "$app" ] || { echo "$app is already there: use a fresh work folder"; exit 1; }
mkdir -p "$app/Contents/MacOS" "$app/Contents/Helpers" "$app/Contents/Resources"
clang -fobjc-arc -O2 -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 -framework Cocoa "$here/AirProcApp.m" -o "$app/Contents/MacOS/AirProc"
cp "$work/build/airproc" "$app/Contents/Helpers/airproc"
cp "$ffmpeg" "$app/Contents/Helpers/ffmpeg"
chmod 755 "$app/Contents/Helpers/airproc" "$app/Contents/Helpers/ffmpeg"
sed "s/@VERSION@/$ver/g" "$here/Info.plist.in" > "$app/Contents/Info.plist"
ditto --norsrc --noextattr "$top/web" "$app/Contents/Resources/web"
cp "$top/LICENSE" "$app/Contents/Resources/LICENSE.txt"
cp "$top/mac/README.txt" "$app/Contents/Resources/README.txt"
cp "$top/docs/https.md" "$app/Contents/Resources/HTTPS.txt"
ditto --norsrc --noextattr "$top/packaging/ffmpeg" "$app/Contents/Resources/ffmpeg-licence"

# The icon, from the logo: macOS icons sit on a square with a margin round them.
set="$work/AirProc.iconset"; mkdir -p "$set"
for s in 16 32 128 256 512; do
    rsvg-convert -w $s -h $s "$top/web/assets/logo-mark.svg" -o "$set/icon_${s}x${s}.png"
    rsvg-convert -w $((s * 2)) -h $((s * 2)) "$top/web/assets/logo-mark.svg" -o "$set/icon_${s}x${s}@2x.png"
done
iconutil -c icns "$set" -o "$app/Contents/Resources/AirProc.icns"
for f in MacOS/AirProc Helpers/airproc Helpers/ffmpeg; do echo "$f: $(lipo -archs "$app/Contents/$f")"; done
echo "Built $app (version $ver)"
