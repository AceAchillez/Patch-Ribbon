#!/bin/bash
# Without arguments: deterministic state, callback and recovery tests. No audio is played.
#
# ./macos/verify.sh latency "Patch Ribbon Cable A" "Patch Ribbon Cable B" [pulses]
#   Measures a real route between two loopback devices. Quiet pulses play into the
#   first and are recorded from the second. The delay is the difference between the
#   Core Audio device times of the same pulse. "total" covers capture, the Patch
#   Ribbon buffer and resampler, and playback. "baseline" records the first device
#   directly. Neither includes the buffering of the app that plays or records.
#   The last line is JSON. Needs microphone access. Quit Patch Ribbon first.
#
# ./macos/verify.sh recover source-device destination-device
#   Suspends and resumes a live route, then simulates a device open that hangs.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
app="$root/build/macos/Patch Ribbon Verify.app"
mkdir -p "$app/Contents/MacOS"
cp "$root/macos/Info.plist" "$app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c 'Set CFBundleExecutable Verify' -c 'Set CFBundleIdentifier com.aceachillez.patchribbon.verify' \
    -c 'Set CFBundleName Patch Ribbon Verify' -c 'Set CFBundleDisplayName Patch Ribbon Verify' "$app/Contents/Info.plist"
xcrun clang++ -std=c++20 -O2 -fobjc-arc -mmacosx-version-min=14.2 -Wall -Wextra -DPATCH_RIBBON_VERIFY \
    -I"$root/src" "$root/macos/verify.mm" "$root/macos/RouteState.mm" "$root/macos/AudioGraph.mm" \
    -framework AppKit -framework CoreAudio -framework AudioToolbox -framework AVFoundation -o "$app/Contents/MacOS/Verify"
codesign --force --sign "${PATCH_RIBBON_SIGN_IDENTITY:--}" "$app"
for tag in primary decoy; do
    if [ "$tag" = primary ]; then name=Primary; else name=Decoy; fi
    fixture="$root/build/macos/Patch Ribbon Fixture $name.app"
    mkdir -p "$fixture/Contents/MacOS"
    cp "$app/Contents/Info.plist" "$fixture/Contents/Info.plist"
    /usr/libexec/PlistBuddy -c "Set CFBundleIdentifier com.aceachillez.patchribbon.fixture.$tag" \
        -c "Set CFBundleName Patch Ribbon Fixture $name" -c "Set CFBundleDisplayName Patch Ribbon Fixture $name" \
        "$fixture/Contents/Info.plist"
    cp "$app/Contents/MacOS/Verify" "$fixture/Contents/MacOS/Verify"
    codesign --force --sign "${PATCH_RIBBON_SIGN_IDENTITY:--}" "$fixture"
done
if [ $# = 0 ]; then
    xcrun clang++ -std=c++20 -O1 -fobjc-arc -mmacosx-version-min=14.2 -Wall -Wextra \
        "$root/tests/mac-cable-restart.mm" "$root/macos/CableManager.mm" \
        -framework Foundation -framework CoreAudio -framework Security -o "$root/build/macos/cable-restart-test"
    "$root/build/macos/cable-restart-test"
fi
exec "$app/Contents/MacOS/Verify" "$@"
