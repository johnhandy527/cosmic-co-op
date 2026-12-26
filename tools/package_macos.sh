#!/usr/bin/env bash
# Verify and package an unsigned Intel macOS app bundle as a ZIP archive.
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: $0 <Galaxy2Coop.app> <output.zip>" >&2
    exit 2
fi
app="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
output="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
[[ "$(basename "$app")" == Galaxy2Coop.app ]]
[[ -d "$app/Contents/MacOS" ]]
[[ -x "$app/Contents/MacOS/Galaxy2Coop" ]]
plutil -lint "$app/Contents/Info.plist"
[[ "$(plutil -extract CFBundleExecutable raw "$app/Contents/Info.plist")" == Galaxy2Coop ]]
[[ "$(plutil -extract CFBundlePackageType raw "$app/Contents/Info.plist")" == APPL ]]
[[ "$(plutil -extract LSMinimumSystemVersion raw "$app/Contents/Info.plist")" == 13.0 ]]
[[ "$(xcrun lipo -archs "$app/Contents/MacOS/Galaxy2Coop")" == x86_64 ]]
xcrun vtool -show-build "$app/Contents/MacOS/Galaxy2Coop" | grep -E 'platform +MACOS$'

for resource in sb4e01_symbols.txt coop_sync_actors.txt coop_sync_bosses.txt; do
    [[ -s "$app/Contents/MacOS/data/$resource" ]] || { echo "Missing app resource: $resource" >&2; exit 1; }
done
for forbidden in game_data main.dol '*.rvz' '*.iso' '*.wbfs' embedded.mobileprovision _CodeSignature; do
    if [[ -n "$(find "$app" -iname "$forbidden" -print -quit)" ]]; then
        echo "Unexpected entry in unsigned app: $forbidden" >&2
        exit 1
    fi
done

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
ditto -c -k --keepParent "$app" "$stage/Galaxy2Coop-macOS-unsigned.zip"
unzip -tq "$stage/Galaxy2Coop-macOS-unsigned.zip"
mv "$stage/Galaxy2Coop-macOS-unsigned.zip" "$output"
