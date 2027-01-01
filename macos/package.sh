#!/bin/bash
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 <signed Patch Ribbon.app> <new output directory>" >&2
    exit 2
fi

root="$(cd "$(dirname "$0")/.." && pwd)"
source_app="$(cd -- "$1" && pwd)"
output="$2"
identity="${PATCH_RIBBON_SIGN_IDENTITY:?Set PATCH_RIBBON_SIGN_IDENTITY to the Developer ID Application identity used to build the app.}"
profile=Roundtrip-Office-Notary
team_requirement='anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists and certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = "WN46WC33WM"'

version="$(<"$root/VERSION")"
app_version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$source_app/Contents/Info.plist")"
if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ || "$app_version" != "$version" ]]; then
    echo "The signed app version ($app_version) must match VERSION ($version)." >&2
    exit 1
fi

driver_path=Contents/Resources/Drivers/PatchRibbonCable.driver
codesign --verify --deep --strict -R="$team_requirement and identifier \"com.aceachillez.patchribbon\"" "$source_app"
codesign --verify --deep --strict -R="$team_requirement and identifier \"com.patchribbon.driver.cable\"" "$source_app/$driver_path"
if [[ "$(lipo -archs "$source_app/Contents/MacOS/PatchRibbon")" != arm64 ||
      "$(lipo -archs "$source_app/$driver_path/Contents/MacOS/PatchRibbonCable")" != arm64 ]]; then
    echo "The Apple Silicon release requires an arm64 app and cable driver." >&2
    exit 1
fi

xcrun notarytool history --keychain-profile "$profile" --output-format json >/dev/null

mkdir -p -- "$(dirname -- "$output")"
mkdir -- "$output"
output="$(cd -- "$output" && pwd)"
staging="$(mktemp -d "$output/.packaging.XXXXXX")"
trap 'rm -rf -- "$staging"' EXIT

notarize() {
    local artifact="$1" name receipt submission status
    name="$(basename -- "$artifact")"
    receipt="$output/$name.notary-submission.json"
    xcrun notarytool submit "$artifact" --keychain-profile "$profile" --wait --output-format json >"$receipt"
    submission="$(plutil -extract id raw -o - "$receipt")"
    status="$(plutil -extract status raw -o - "$receipt")"
    xcrun notarytool log "$submission" --keychain-profile "$profile" "$output/$name.notary-log.json"
    if [[ "$status" != Accepted ]]; then
        echo "Apple returned '$status' for $name. See $output/$name.notary-log.json." >&2
        return 1
    fi
}

mkdir "$staging/image"
app="$staging/image/Patch Ribbon.app"
archive="$staging/PatchRibbon-$version-app.zip"
ditto "$source_app" "$app"
codesign --verify --deep --strict "$app"
ditto -c -k --keepParent "$app" "$archive"
notarize "$archive"
xcrun stapler staple "$app"
xcrun stapler validate "$app"

ln -s /Applications "$staging/image/Applications"
cp "$root/LICENSE" "$staging/image/LICENSE.txt"
cp "$root/Patch-Ribbon-User-Manual.pdf" "$staging/image/"
ditto "$root/licenses" "$staging/image/licenses"

image_name="PatchRibbon-$version-macOS-Apple-Silicon"
dmg="$staging/$image_name.dmg"
hdiutil create -srcfolder "$staging/image" -volname "Patch Ribbon $version" -fs HFS+ -format UDZO "$dmg"
codesign --sign "$identity" --timestamp --identifier "$image_name" "$dmg"
codesign --verify --strict -R="$team_requirement" "$dmg"
notarize "$dmg"
xcrun stapler staple "$dmg"
xcrun stapler validate "$dmg"
codesign --verify --strict -R="$team_requirement" "$dmg"
spctl --assess --type open --context context:primary-signature --verbose=4 "$dmg"

(cd "$staging" && shasum -a 256 "$image_name.dmg" >SHA256SUMS.txt)
mv "$dmg" "$staging/SHA256SUMS.txt" "$output/"
printf '%s\n' "$output/$image_name.dmg"
