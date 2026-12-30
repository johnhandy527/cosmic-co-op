#!/usr/bin/env bash
# Builds the iOS app (aarch64-apple-ios, iOS 16 or newer) and packs it as an UNSIGNED .ipa.
# Run on a Mac with Xcode (or its command line tools) and Rust (`rustup target add
# aarch64-apple-ios`). See docs/IOS_PORT.md.
#
#   ios/build-ipa.sh --stand-in                 engine only: the program with game/stand-in in place
#                                               of the game's code. It compiles, links and packs,
#                                               but does not play. Nothing of the game is in it.
#   ios/build-ipa.sh --game-code <dir>          the game: <dir> is the `code` folder that
#                                               `sb4 recompile` wrote from YOUR disc (it holds
#                                               table/Cargo.toml), usually game/code. The IPA then
#                                               holds code made from your game: keep it private.
# Options:
#   --out <dir>        where the .ipa goes (default: ios/build)
#   --bundle-id <id>   CFBundleIdentifier (default: io.github.zaluigi.cosmic-co-op-r.ios)
#   --min-ios <ver>    MinimumOSVersion and IPHONEOS_DEPLOYMENT_TARGET (default: 16.0)
#   --build <n>        CFBundleVersion (default: the commit count)
#   --no-fetch         do not run ios/fetch-deps.sh (ios/deps must already hold MoltenVK and SDL)
#
# The game's files (sys/main.dol and files/ from your disc) are never packed: the player copies
# them into the app's Documents/extracted with the Files app. Sign the IPA yourself (Sideloadly,
# AltStore, SideStore, or codesign with your team) before installing it.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
ios="$root/ios"
mode="" game_code="" out="$ios/build" bundle_id="io.github.zaluigi.cosmic-co-op-r.ios" min_ios="16.0" build_no="" fetch=1
while [ $# -gt 0 ]; do
  case "$1" in
    --stand-in) mode=stand-in ;;
    --game-code) mode=game; game_code="${2:?--game-code needs a folder}"; shift ;;
    --out) out="${2:?}"; shift ;;
    --bundle-id) bundle_id="${2:?}"; shift ;;
    --min-ios) min_ios="${2:?}"; shift ;;
    --build) build_no="${2:?}"; shift ;;
    --no-fetch) fetch=0 ;;
    -h|--help) sed -n '2,26p' "$0"; exit 0 ;;
    *) echo "error: unknown argument $1 (see --help)" >&2; exit 2 ;;
  esac
  shift
done
[ -n "$mode" ] || { echo "error: say --stand-in or --game-code <dir> (see --help)" >&2; exit 2; }
[ "$(uname -s)" = Darwin ] || { echo "error: the iOS app is built on macOS (Xcode's SDK and linker)" >&2; exit 1; }
command -v xcrun >/dev/null || { echo "error: Xcode's command line tools are missing (xcode-select --install)" >&2; exit 1; }
xcrun --sdk iphoneos --show-sdk-path >/dev/null || { echo "error: no iPhoneOS SDK: install Xcode" >&2; exit 1; }
rustup target list --installed 2>/dev/null | grep -qx aarch64-apple-ios || rustup target add aarch64-apple-ios

[ "$fetch" = 1 ] && "$ios/fetch-deps.sh"
moltenvk="$ios/deps/MoltenVK.xcframework/ios-arm64/libMoltenVK.a"
sdl="$ios/deps/SDL3.xcframework/ios-arm64/SDL3.framework"
[ -f "$moltenvk" ] || { echo "error: $moltenvk missing (ios/fetch-deps.sh)" >&2; exit 1; }
[ -d "$sdl" ] || { echo "error: $sdl missing (ios/fetch-deps.sh)" >&2; exit 1; }

# The game's code goes where the game workspace takes it (game/code, members "code/*"). What this
# script puts there it takes away again; a game/code it did not put there is never touched.
code="$root/game/code"
made_code=""
cleanup() { if [ -n "$made_code" ]; then rm -rf "$made_code"; fi; }
trap cleanup EXIT
case "$mode" in
  stand-in)
    if [ -e "$code" ]; then
      echo "error: $code exists (your recompiled game, or a stand-in left there): move it away for an engine-only build, or use --game-code $code" >&2; exit 1
    fi
    mkdir -p "$code" && cp -R "$root/game/stand-in" "$code/table" && made_code="$code"
    ;;
  game)
    game_code="$(cd "$game_code" && pwd)"
    [ -f "$game_code/table/Cargo.toml" ] || { echo "error: $game_code/table/Cargo.toml missing: --game-code takes the folder sb4 recompile wrote (game/code)" >&2; exit 1; }
    if [ "$game_code" != "$code" ]; then
      if [ -e "$code" ]; then echo "error: $code exists and is not $game_code: move one of them" >&2; exit 1; fi
      ln -s "$game_code" "$code" && made_code="$code"
    fi
    ;;
esac

version="$(sed -n 's/^version *= *"\(.*\)"/\1/p' "$root/Cargo.toml" | head -n 1)"
[ -n "$build_no" ] || build_no="$(git -C "$root" rev-list --count HEAD 2>/dev/null || echo 1)"

echo "== building the game for aarch64-apple-ios ($mode), iOS $min_ios"
(
  cd "$root/game"
  export IPHONEOS_DEPLOYMENT_TARGET="$min_ios"
  export SB4_IOS_MOLTENVK_LIB="$moltenvk"
  # (Not --locked: the lock file names the generated crates too.)
  cargo build --release --target aarch64-apple-ios -p sb4-game
)
exe="$root/game/target/aarch64-apple-ios/release/sb4-game"
[ -f "$exe" ] || { echo "error: $exe was not built" >&2; exit 1; }

echo "== packing the app"
stage="$out/stage"
app="$stage/Payload/CosmicCoop.app"
rm -rf "$stage" && mkdir -p "$app/Frameworks"
cp "$exe" "$app/sb4-game"
sed -e "s|@EXECUTABLE@|sb4-game|" -e "s|@BUNDLE_ID@|$bundle_id|" -e "s|@VERSION@|$version|" \
    -e "s|@BUILD@|$build_no|" -e "s|@MIN_IOS@|$min_ios|" "$ios/Info.plist.in" > "$app/Info.plist"
plutil -lint "$app/Info.plist" >/dev/null
printf 'APPL????' > "$app/PkgInfo"
cp -R "$sdl" "$app/Frameworks/SDL3.framework"
# What comes with the program (shipped_folder in game/app/src/main.rs: beside the program).
# Engine only: just what the repository holds. With the game: the folders `sb4 build` filled from
# your game's files too (characters' models, loading pictures).
if [ "$mode" = stand-in ]; then
  (cd "$root" && git ls-files -z costumes | xargs -0 tar -cf -) | (cd "$app" && tar -xf -)
else
  for folder in costumes loading; do
    if [ -d "$root/$folder" ]; then cp -R "$root/$folder" "$app/$folder"; fi
  done
fi

echo "== checking the app"
file "$app/sb4-game" | grep -q 'arm64' || { echo "error: the program is not arm64" >&2; exit 1; }
# LC_BUILD_VERSION platform 2 is iOS (not the simulator, 7; not macOS, 1).
otool -l "$app/sb4-game" | grep -A3 LC_BUILD_VERSION | grep -q 'platform 2' || { echo "error: the program is not built for iOS devices" >&2; exit 1; }
echo "   ok: arm64, LC_BUILD_VERSION platform 2 (iOS devices)"
nm -gU "$app/sb4-game" | grep -q ' _vkGetInstanceProcAddr$' || { echo "error: MoltenVK's vkGetInstanceProcAddr is not exported by the program (the renderer finds it there)" >&2; exit 1; }
echo "   ok: nm -gU: $(nm -gU "$app/sb4-game" | grep ' _vkGetInstanceProcAddr$')"
if otool -L "$app/sb4-game" | grep -v "$app" | grep -E '\.dylib|\.framework' | grep -vE '^\s*/(usr/lib|System/Library)/' | grep -q .; then
  echo "error: the program links a library from outside the system and the app:" >&2; otool -L "$app/sb4-game" >&2; exit 1
fi
echo "   ok: links only the system's libraries and frameworks"

mkdir -p "$out"
if [ "$mode" = stand-in ]; then
  ipa="$out/CosmicCoop-iOS-engine-only-unsigned.ipa"
else
  ipa="$out/CosmicCoop-iOS-PRIVATE-with-game-unsigned.ipa"
fi
rm -f "$ipa"
(cd "$stage" && zip -qry "$ipa" Payload)
rm -rf "$stage"
echo "== $ipa ($(du -h "$ipa" | cut -f1))"
if [ "$mode" = stand-in ]; then
  echo "   Engine only: it starts SDL and Vulkan but has no game to play (game/stand-in)."
else
  echo "   It holds code made from YOUR disc: keep it on your own devices, never publish it."
fi
echo "   Unsigned: sign it (Sideloadly, AltStore, SideStore, codesign) before installing."
