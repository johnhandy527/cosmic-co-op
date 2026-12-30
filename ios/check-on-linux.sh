#!/usr/bin/env bash
# Type-checks the game's program for iOS (aarch64-apple-ios) on Linux, with no Apple SDK:
# `cargo check` with game/stand-in in place of the game's code. Nothing is linked and nothing
# runs; a real build needs a Mac (ios/build-ipa.sh).
#
# Some crates compile C in their build scripts (bzip2, lzma). With no iOS compiler here, those are
# compiled against Zig's macOS headers by a stand-in compiler that exists only for this check: the
# objects it makes are never linked into anything. Needs `zig` on PATH (or ZIG=<path>), e.g.
# the `zig` binary of `pip install ziglang` (ZIG=$(python3 -c "import ziglang,os;print(os.path.dirname(ziglang.__file__))")/zig).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
zig="${ZIG:-zig}"
rustup target list --installed 2>/dev/null | grep -qx aarch64-apple-ios || rustup target add aarch64-apple-ios

tools="$(mktemp -d)"
made_code=""
cleanup() { rm -rf "$tools"; if [ -n "$made_code" ]; then rm -rf "$made_code"; fi; }
trap cleanup EXIT
for kind in cc c++; do
  cat > "$tools/ios-$kind" <<WRAP
#!/usr/bin/env bash
# CHECK ONLY: not an iOS compiler (see ios/check-on-linux.sh).
out=(); skip=0
for a in "\$@"; do
  if [ \$skip = 1 ]; then skip=0; continue; fi
  case "\$a" in
    -arch|-isysroot|-target) skip=1 ;;
    --target=*|-mios-version-min=*|-miphoneos-version-min=*|-fembed-bitcode) ;;
    *) out+=("\$a") ;;
  esac
done
exec $zig $kind -target aarch64-macos "\${out[@]}"
WRAP
  chmod +x "$tools/ios-$kind"
done
printf '#!/bin/sh\nexec %s ar "$@"\n' "$zig" > "$tools/ios-ar"; chmod +x "$tools/ios-ar"
# cc-rs asks xcrun for the SDK's folder: one that is empty will do for a check.
mkdir -p "$tools/iPhoneOS.sdk"
printf '#!/bin/sh\ncase "$*" in *version*) echo 17.0 ;; *) echo %s ;; esac\n' "$tools/iPhoneOS.sdk" > "$tools/xcrun"; chmod +x "$tools/xcrun"
export PATH="$tools:$PATH" SDKROOT="$tools/iPhoneOS.sdk"
export CC_aarch64_apple_ios="$tools/ios-cc" CXX_aarch64_apple_ios="$tools/ios-c++" AR_aarch64_apple_ios="$tools/ios-ar"

code="$root/game/code"
if [ ! -e "$code" ]; then
  mkdir -p "$code" && cp -R "$root/game/stand-in" "$code/table" && made_code="$code"
fi
cd "$root/game"
cargo check --release --target aarch64-apple-ios -p sb4-game
# The lock file names the generated crates: leave it as the repository has it.
if [ -n "$made_code" ]; then git -C "$root" checkout -- game/Cargo.lock 2>/dev/null || true; fi
