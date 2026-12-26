#!/usr/bin/env bash
# Verify and package the Xcode device build as an unsigned IPA.
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Usage: $0 <Galaxy2Coop.app> <output.ipa>" >&2
    exit 2
fi
app="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
output="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
[[ "$(basename "$app")" == Galaxy2Coop.app ]]
[[ -x "$app/Galaxy2Coop" ]]
plutil -lint "$app/Info.plist"
[[ "$(plutil -extract CFBundleExecutable raw "$app/Info.plist")" == Galaxy2Coop ]]
[[ "$(plutil -extract CFBundleSupportedPlatforms.0 raw "$app/Info.plist")" == iPhoneOS ]]
[[ "$(xcrun lipo -archs "$app/Galaxy2Coop")" == arm64 ]]
xcrun vtool -show-build "$app/Galaxy2Coop" | grep -E 'platform +IOS$'

for resource in sb4e01_symbols.txt coop_sync_actors.txt coop_sync_bosses.txt; do
    [[ -s "$app/data/$resource" ]] || { echo "Missing app resource: $resource" >&2; exit 1; }
done
for forbidden in game_data main.dol '*.rvz' '*.iso' '*.wbfs' embedded.mobileprovision _CodeSignature; do
    if [[ -n "$(find "$app" -iname "$forbidden" -print -quit)" ]]; then
        echo "Unexpected entry in unsigned app: $forbidden" >&2
        exit 1
    fi
done

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir "$stage/Payload"
ditto "$app" "$stage/Payload/Galaxy2Coop.app"
(cd "$stage" && /usr/bin/zip -qry Galaxy2Coop.ipa Payload)
unzip -tq "$stage/Galaxy2Coop.ipa"
mv "$stage/Galaxy2Coop.ipa" "$output"
