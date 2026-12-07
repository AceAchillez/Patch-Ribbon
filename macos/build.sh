#!/bin/bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
output="${1:-$root/build/macos}"
mkdir -p "$output"
output="$(cd "$output" && pwd)"
app="$output/Patch Ribbon.app"
resources="$app/Contents/Resources"
icons="$(mktemp -d)"
trap 'rm -rf "$icons"' EXIT
mkdir -p "$app/Contents/MacOS" "$resources/ui" "$icons/PatchRibbon.iconset"

npm --prefix "$root/ui" run build
ditto "$root/ui/dist" "$resources/ui"
cp "$root/macos/Info.plist" "$app/Contents/Info.plist"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$root/assets/patch-ribbon-icon-512.png" \
        --out "$icons/PatchRibbon.iconset/icon_${size}x${size}.png" >/dev/null
    sips -z "$((2 * size))" "$((2 * size))" "$root/assets/patch-ribbon-icon-512.png" \
        --out "$icons/PatchRibbon.iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons/PatchRibbon.iconset" -o "$resources/PatchRibbon.icns"

xcrun clang++ -std=c++20 -O2 -fobjc-arc -mmacosx-version-min=14.2 -Wall -Wextra \
    -I"$root/src" "$root/macos/main.mm" "$root/macos/RouteState.mm" "$root/macos/AudioGraph.mm" \
    -framework AppKit -framework CoreAudio -framework AudioToolbox -framework AVFoundation -framework WebKit -framework Carbon -o "$app/Contents/MacOS/PatchRibbon"
identity="${PATCH_RIBBON_SIGN_IDENTITY:--}"
if [ "$identity" = - ]; then
    codesign --force --sign - "$app"
else
    codesign --force --options runtime --entitlements "$root/macos/AudioInput.entitlements" --sign "$identity" "$app"
fi
codesign --verify --strict "$app"
printf '%s\n' "$app"
