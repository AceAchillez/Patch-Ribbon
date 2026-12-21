#!/bin/bash
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/../../.." && pwd)"
output="${1:-$repo_root/build/macos}"
mkdir -p "$output"
output="$(cd "$output" && pwd)"

stage="$(mktemp -d "$output/.cable-build.XXXXXX")"
trap 'rm -rf "$stage"' EXIT

bundle="$stage/PatchRibbonCable.driver"
mkdir -p "$bundle/Contents/MacOS"
cp "$script_dir/Info.plist" "$bundle/Contents/Info.plist"

arch_flags=()
if [[ -n "${PATCH_RIBBON_ARCH:-}" ]]; then
    for a in $PATCH_RIBBON_ARCH; do
        arch_flags+=(-arch "$a")
    done
else
    arch_flags+=(-arch "$(uname -m)")
fi

xcrun clang++ \
    "${arch_flags[@]}" \
    -mmacosx-version-min=14.2 \
    -std=c++20 \
    -O2 \
    -Wall \
    -Wextra \
    -bundle \
    -I"$script_dir" \
    "$script_dir/PatchRibbonCable.cpp" \
    -framework CoreAudio \
    -framework CoreFoundation \
    -o "$bundle/Contents/MacOS/PatchRibbonCable"

if ! nm -gU "$bundle/Contents/MacOS/PatchRibbonCable" | grep -q '_PatchRibbonCableMain'; then
    echo "Expected exported symbol _PatchRibbonCableMain not found in bundle binary." >&2
    exit 1
fi

identity="${PATCH_RIBBON_SIGN_IDENTITY:--}"
if [[ "$identity" == "-" ]]; then
    codesign --force --sign - "$bundle"
else
    codesign --force --options runtime --timestamp --sign "$identity" "$bundle"
fi

codesign --verify --deep --strict "$bundle"

target="$output/PatchRibbonCable.driver"
if [[ -e "$target" ]]; then
    [[ -f "$target/Contents/MacOS/PatchRibbonCable" ]] || {
        echo "Unexpected bundle at $target" >&2
        exit 1
    }
    mv "$target" "$stage/previous.driver"
fi
if ! mv "$bundle" "$target"; then
    [[ ! -e "$stage/previous.driver" ]] || mv "$stage/previous.driver" "$target"
    exit 1
fi

if [[ "${PATCH_RIBBON_TEST_HAL:-0}" == "1" ]]; then
    mkdir -p "$output/tests"
    test_bin="$output/tests/test-patchribbon-cable-hal"
    xcrun clang++ \
        "${arch_flags[@]}" \
        -mmacosx-version-min=14.2 \
        -std=c++20 \
        -O2 \
        -Wall \
        -Wextra \
        -I"$script_dir" \
        "$script_dir/test_hal.cpp" \
        "$script_dir/PatchRibbonCable.cpp" \
        -framework CoreAudio \
        -framework CoreFoundation \
        -o "$test_bin"
    "$test_bin"
fi

printf '%s\n' "$target"
