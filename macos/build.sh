#!/bin/bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
output="${1:-$root/build/macos}"
mkdir -p "$output"
output="$(cd "$output" && pwd)"
icons="$(mktemp -d "$output/.native-build.XXXXXX")"
app="$icons/Patch Ribbon.app"
resources="$app/Contents/Resources"
trap 'rm -rf "$icons"' EXIT
qt="${QT_ROOT:-$HOME/Qt/6.11.3/macos}"
if [[ ! -x "$qt/libexec/rcc" || ! -x "$qt/bin/macdeployqt" ]]; then
    echo "Set QT_ROOT to a Qt 6 macOS SDK with Qt Widgets and Qt SVG." >&2
    exit 1
fi
# The 6.8.3 Cocoa plugin crashed while releasing accessibility elements on exit.
version="$("$qt/bin/qmake" -query QT_VERSION)"
IFS=. read -r major minor patch <<< "$version"
if (( major != 6 || minor < 11 || (minor == 11 && patch < 3) )); then
    echo "Use Qt 6.11.3 or later in the Qt 6 series for macOS (found $version)." >&2
    exit 1
fi
release="$(tr -d '[:space:]' < "$root/VERSION")"
if [[ ! "$release" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]?)\.(0|[1-9][0-9]?)$ ]]; then
    echo "VERSION must hold one major.minor.patch line (found '$release')." >&2
    exit 1
fi
bundle_version=$((BASH_REMATCH[1] * 10000 + BASH_REMATCH[2] * 100 + BASH_REMATCH[3]))
mkdir -p "$app/Contents/MacOS" "$resources" "$icons/PatchRibbon.iconset"

"$qt/libexec/rcc" "$root/native/resources.qrc" -o "$icons/resources.cpp"
cp "$root/macos/Info.plist" "$app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set CFBundleShortVersionString $release" -c "Set CFBundleVersion $bundle_version" \
    "$app/Contents/Info.plist"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$root/assets/patch-ribbon-icon-512.png" \
        --out "$icons/PatchRibbon.iconset/icon_${size}x${size}.png" >/dev/null
    sips -z "$((2 * size))" "$((2 * size))" "$root/assets/patch-ribbon-icon-512.png" \
        --out "$icons/PatchRibbon.iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons/PatchRibbon.iconset" -o "$resources/PatchRibbon.icns"

identity="${PATCH_RIBBON_SIGN_IDENTITY:--}"
PATCH_RIBBON_SIGN_IDENTITY="$identity" PATCH_RIBBON_TEST_HAL="${PATCH_RIBBON_TEST_HAL:-0}" \
    bash "$root/drivers/macos/PatchRibbonCable/build.sh" "$icons/driver"
driver_src="$icons/driver/PatchRibbonCable.driver"
if [[ ! -d "$driver_src" && -d "$icons/driver/Contents" ]]; then
    driver_src="$icons/driver"
fi
[[ -d "$driver_src" ]] || { echo "Expected built HAL driver at $driver_src" >&2; exit 1; }
mkdir -p "$resources/Drivers"
ditto "$driver_src" "$resources/Drivers/PatchRibbonCable.driver"
chmod -R u+rwX,go+rX "$resources/Drivers/PatchRibbonCable.driver"

common=(-std=c++20 -O2 -mmacosx-version-min=14.2 -Wall -Wextra -DQT_NO_KEYWORDS -I"$root/native"
    -F"$qt/lib" -framework QtCore -framework QtGui -framework QtWidgets -framework QtSvg
    "$root"/native/*.cpp "$icons/resources.cpp")
xcrun clang++ "${common[@]}" -fobjc-arc -Wl,-rpath,@executable_path/../Frameworks \
    -I"$root/src" "$root/macos/main.mm" "$root/macos/RouteState.mm" "$root/macos/AudioGraph.mm" "$root/macos/CableManager.mm" \
    -framework AppKit -framework CoreAudio -framework AudioToolbox -framework AVFoundation -framework Carbon -framework Security -o "$app/Contents/MacOS/PatchRibbon"
if [ "$identity" = - ]; then
    "$qt/bin/macdeployqt" "$app" -always-overwrite -codesign=-
    codesign --force --sign - "$resources/Drivers/PatchRibbonCable.driver"
    codesign --force --sign - "$app"
else
    "$qt/bin/macdeployqt" "$app" -always-overwrite -sign-for-notarization="$identity"
    codesign --force --options runtime --timestamp --sign "$identity" "$resources/Drivers/PatchRibbonCable.driver"
    codesign --force --options runtime --timestamp --entitlements "$root/macos/AudioInput.entitlements" --sign "$identity" "$app"
fi
codesign --verify --deep --strict "$resources/Drivers/PatchRibbonCable.driver"
codesign --verify --deep --strict "$app"
if [[ "${PATCH_RIBBON_TEST_UI:-0}" == 1 ]]; then
    mkdir -p "$output/tests"
    xcrun clang++ "${common[@]}" -Wl,-rpath,"$qt/lib" "$root/tests/native.cpp" -o "$output/tests/native-test"
    QT_QPA_PLATFORM=offscreen QT_PLUGIN_PATH="$qt/plugins" "$output/tests/native-test" "$output/tests"
fi
target="$output/Patch Ribbon.app"
if [[ -e "$target" ]]; then
    [[ -f "$target/Contents/MacOS/PatchRibbon" ]] || { echo "Unexpected bundle at $target" >&2; exit 1; }
    mv "$target" "$icons/previous.app"
fi
if ! mv "$app" "$target"; then
    [[ ! -e "$icons/previous.app" ]] || mv "$icons/previous.app" "$target"
    exit 1
fi
app="$target"
printf '%s\n' "$app"
