#!/usr/bin/env bash
# Fetches what the iOS app is built with into ios/deps (git-ignored), each checked against the
# SHA-256 its maker's GitHub release lists:
#   - MoltenVK 1.4.2 for iOS (Khronos): the static MoltenVK.xcframework, linked into the program;
#   - SDL 3.4.22 (libsdl-org): SDL3.xcframework from the release's disk image, whose ios-arm64
#     SDL3.framework the app carries in Frameworks/ (the program opens it while it runs).
# The same versions as the macOS app (tools/sb4/src/libs.rs). Needs macOS (hdiutil) for SDL's
# disk image. Nothing of the game is fetched.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
deps="$here/deps"
mkdir -p "$deps/downloads"

MOLTENVK_URL="https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-ios.tar"
MOLTENVK_SHA256="b5d947b1660e6e9fed40b9cd2387e160aaab9e80b775c0cef7e14059405178c1"
SDL_URL="https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.dmg"
SDL_SHA256="9f5e89a9280b25ed82fc74f647d56fc75e5aac10da3e79851db43c9725365231"

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

fetch() { # url sha256 file
  local url="$1" want="$2" file="$3"
  if [ -f "$file" ] && [ "$(sha256 "$file")" = "$want" ]; then return 0; fi
  echo "Downloading $url"
  curl -fL --retry 3 -o "$file.part" "$url"
  local got; got="$(sha256 "$file.part")"
  if [ "$got" != "$want" ]; then rm -f "$file.part"; echo "error: $url: SHA-256 $got, expected $want" >&2; exit 1; fi
  mv "$file.part" "$file"
}

if [ ! -f "$deps/MoltenVK.xcframework/ios-arm64/libMoltenVK.a" ]; then
  fetch "$MOLTENVK_URL" "$MOLTENVK_SHA256" "$deps/downloads/MoltenVK-ios.tar"
  rm -rf "$deps/moltenvk-tmp" && mkdir -p "$deps/moltenvk-tmp"
  tar -xf "$deps/downloads/MoltenVK-ios.tar" -C "$deps/moltenvk-tmp"
  rm -rf "$deps/MoltenVK.xcframework"
  mv "$deps/moltenvk-tmp/MoltenVK/MoltenVK/static/MoltenVK.xcframework" "$deps/MoltenVK.xcframework"
  rm -rf "$deps/moltenvk-tmp"
fi
echo "MoltenVK: $deps/MoltenVK.xcframework/ios-arm64/libMoltenVK.a"

if [ ! -d "$deps/SDL3.xcframework/ios-arm64/SDL3.framework" ]; then
  if ! command -v hdiutil >/dev/null; then
    echo "error: SDL's iOS framework comes in a disk image, which only macOS opens (hdiutil)" >&2; exit 1
  fi
  fetch "$SDL_URL" "$SDL_SHA256" "$deps/downloads/SDL3.dmg"
  mnt="$(mktemp -d)"
  hdiutil attach -nobrowse -readonly -mountpoint "$mnt" "$deps/downloads/SDL3.dmg" >/dev/null
  trap 'hdiutil detach "$mnt" >/dev/null 2>&1 || true' EXIT
  found="$(find "$mnt" -maxdepth 3 -name SDL3.xcframework -type d | head -n 1)"
  if [ -z "$found" ]; then echo "error: no SDL3.xcframework in SDL's disk image" >&2; exit 1; fi
  rm -rf "$deps/SDL3.xcframework"
  cp -R "$found" "$deps/SDL3.xcframework"
  hdiutil detach "$mnt" >/dev/null; trap - EXIT
  if [ ! -d "$deps/SDL3.xcframework/ios-arm64/SDL3.framework" ]; then
    echo "error: SDL3.xcframework has no ios-arm64 slice:" >&2; ls "$deps/SDL3.xcframework" >&2; exit 1
  fi
fi
echo "SDL 3: $deps/SDL3.xcframework/ios-arm64/SDL3.framework"
