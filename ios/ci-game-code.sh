#!/usr/bin/env bash
# CI only (.github/workflows/ios-rust.yml, `with_game`): makes game/code, the code `sb4 recompile`
# generates, from the owner's OWN game program, which is kept encrypted outside this repository.
# See docs/IOS_PORT.md, "Getting the game into the IPA". Nothing of the game is in this
# repository, and this script never prints the game's bytes or where its files were put.
#
# Environment (Actions secrets of the repository):
#   GAME_IMAGE_URL   where the encrypted file is: a release asset of a PRIVATE repository,
#                    https://github.com/<owner>/<repo>/releases/download/<tag>/<file>
#                    (read with GAME_REPO_TOKEN through GitHub's API), or any direct-download
#                    https:// URL (read as it is; GAME_REPO_TOKEN not used).
#   GAME_IMAGE_KEY   the passphrase it was encrypted with (openssl enc -aes-256-cbc -pbkdf2
#                    -iter 600000 -md sha256 -salt).
#   GAME_REPO_TOKEN  fine-grained token with Contents: read on that private repository only
#                    (needed for a github.com release URL of a private repository).
# Optional: SB4_BIN (an already built sb4; default: build it), OPENSSL (the openssl to use).
#
# What the encrypted file holds, once decrypted: a tar (plain, .gz, .xz or .bz2) with
# sys/main.dol and sys/boot.bin of the extracted disc (sb4 recompile reads main.dol only; boot.bin
# says which version it is when main.dol was changed), or main.dol alone. A whole extracted disc
# in the tar works too, but only sys/main.dol and sys/boot.bin are used.
set -euo pipefail
set +x # never trace: the commands below hold the secrets and the work folder

root="$(cd "$(dirname "$0")/.." && pwd)"
fail() { echo "::error::$*" >&2; exit 1; }

missing=()
[ -n "${GAME_IMAGE_URL:-}" ] || missing+=(GAME_IMAGE_URL)
[ -n "${GAME_IMAGE_KEY:-}" ] || missing+=(GAME_IMAGE_KEY)
if [ "${#missing[@]}" -gt 0 ]; then
  fail "with_game needs the repository secret(s) ${missing[*]} (Settings > Secrets and variables > Actions). docs/IOS_PORT.md, 'Getting the game into the IPA', says how to make them. Nothing was built."
fi
case "$GAME_IMAGE_URL" in
  https://*) ;;
  file://*) [ "${SB4_CI_SELFTEST:-}" = 1 ] || fail "GAME_IMAGE_URL must be an https:// URL" ;; # local self-test only
  *) fail "GAME_IMAGE_URL must be an https:// URL" ;;
esac
# The passphrase as `-pass file:` reads it: its first line, without a line ending pasted with it.
GAME_IMAGE_KEY="${GAME_IMAGE_KEY%%$'\n'*}"; GAME_IMAGE_KEY="${GAME_IMAGE_KEY%$'\r'}"; export GAME_IMAGE_KEY
in_ci() { [ -n "${GITHUB_ACTIONS:-}" ]; }
mask() { if in_ci && [ -n "$1" ]; then echo "::add-mask::$1"; fi; }
mask "$GAME_IMAGE_URL"; mask "$GAME_IMAGE_KEY"; mask "${GAME_REPO_TOKEN:-}"

if [ -e "$root/game/code" ]; then fail "game/code exists already in the checkout: it must never be committed"; fi

# The work folder: a random name, masked, removed when this script ends whatever happens.
work="$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/w.XXXXXXXXXX")"
mask "$work"; mask "$(basename "$work")"
chmod 700 "$work"
cleanup() { rm -rf "$work"; }
trap cleanup EXIT

# OpenSSL 3 (LibreSSL's openssl may lack -pbkdf2 / -iter on older systems).
pick_openssl() {
  if [ -n "${OPENSSL:-}" ]; then echo "$OPENSSL"; return; fi
  local c
  for c in /opt/homebrew/opt/openssl@3/bin/openssl /usr/local/opt/openssl@3/bin/openssl openssl; do
    if command -v "$c" >/dev/null 2>&1 && "$c" version 2>/dev/null | grep -q '^OpenSSL 3'; then echo "$c"; return; fi
  done
  if command -v brew >/dev/null 2>&1; then
    brew install --quiet openssl@3 >/dev/null 2>&1 || true
    c="$(brew --prefix openssl@3 2>/dev/null)/bin/openssl"
    if [ -x "$c" ]; then echo "$c"; return; fi
  fi
  return 1
}
openssl_bin="$(pick_openssl)" || fail "no OpenSSL 3 to decrypt with"

# 1. sb4, the recompiler (built before anything of the game is on the disk).
if [ -z "${SB4_BIN:-}" ]; then
  echo "== building sb4 (the recompiler)"
  (cd "$root" && cargo build --release -p sb4 --quiet)
  SB4_BIN="$root/target/release/sb4"
fi
[ -x "$SB4_BIN" ] || fail "sb4 was not built"

# 2. Download the encrypted file. curl -s: no progress, and its errors do not name the URL.
echo "== downloading the encrypted game file"
enc="$work/e"
gh_release_re='^https://github\.com/([^/]+)/([^/]+)/releases/download/([^/]+)/([^/?#]+)$'
if [[ "$GAME_IMAGE_URL" =~ $gh_release_re ]]; then
  owner="${BASH_REMATCH[1]}" repo="${BASH_REMATCH[2]}" tag="${BASH_REMATCH[3]}" name="${BASH_REMATCH[4]}"
  mask "$owner/$repo"; mask "$repo"; mask "$tag"; mask "$name"
  [ -n "${GAME_REPO_TOKEN:-}" ] || fail "GAME_IMAGE_URL is a GitHub release asset: add the secret GAME_REPO_TOKEN (fine-grained token, Contents: read on that repository)"
  api=(-fsS --retry 3 -H "Authorization: Bearer $GAME_REPO_TOKEN" -H "X-GitHub-Api-Version: 2022-11-28")
  release="$work/r.json"
  if ! curl "${api[@]}" -H "Accept: application/vnd.github+json" -o "$release" \
       "https://api.github.com/repos/$owner/$repo/releases/tags/$tag" 2>/dev/null; then
    fail "the release of GAME_IMAGE_URL could not be read with GAME_REPO_TOKEN (wrong URL, or the token cannot read that repository's contents, or it expired)"
  fi
  asset_id="$(python3 -c 'import json,sys; r=json.load(open(sys.argv[1])); print(next((str(a["id"]) for a in r.get("assets",[]) if a["name"]==sys.argv[2]),""))' "$release" "$name")"
  [ -n "$asset_id" ] || fail "the release of GAME_IMAGE_URL has no asset of that name"
  if ! curl "${api[@]}" -L -H "Accept: application/octet-stream" -o "$enc" \
       "https://api.github.com/repos/$owner/$repo/releases/assets/$asset_id" 2>/dev/null; then
    fail "the release asset of GAME_IMAGE_URL could not be downloaded"
  fi
else
  if ! curl -fsS -L --retry 3 -o "$enc" "$GAME_IMAGE_URL" 2>/dev/null; then
    fail "GAME_IMAGE_URL could not be downloaded (it must be a direct download, not a web page)"
  fi
fi
echo "   $(( $(wc -c < "$enc") / 1024 )) KiB"

# 3. Decrypt.
echo "== decrypting"
plain="$work/p"
if ! "$openssl_bin" enc -d -aes-256-cbc -pbkdf2 -iter 600000 -md sha256 -pass env:GAME_IMAGE_KEY \
     -in "$enc" -out "$plain" 2>/dev/null; then
  fail "the game file could not be decrypted: GAME_IMAGE_KEY is not the passphrase it was encrypted with, or it was not encrypted with the command in docs/IOS_PORT.md"
fi
rm -f "$enc"

# 4. Unpack: a tar (any compression tar reads) or main.dol alone. Only sys/main.dol and
# sys/boot.bin are kept. Quiet: no file names are listed.
game="$work/g"
mkdir -p "$game/sys"
if tar -tf "$plain" >/dev/null 2>&1; then
  mkdir -p "$work/t"
  tar -xf "$plain" -C "$work/t" 2>/dev/null || fail "the decrypted tar could not be unpacked"
  dol="$(find "$work/t" -type f -name main.dol -path '*/sys/main.dol' | head -n 1)"
  [ -n "$dol" ] || dol="$(find "$work/t" -type f -name main.dol | head -n 1)"
  [ -n "$dol" ] || fail "the decrypted tar has no main.dol (it must hold sys/main.dol of the extracted disc)"
  mv "$dol" "$game/sys/main.dol"
  boot="$(dirname "$dol")/boot.bin"
  if [ -f "$boot" ]; then mv "$boot" "$game/sys/boot.bin"; fi
  rm -rf "$work/t"
else
  mv "$plain" "$game/sys/main.dol"
fi
rm -f "$plain"

# Which version: by main.dol's SHA-256 against the maps in game/regions (only the game ID is shown).
sum="$(shasum -a 256 "$game/sys/main.dol" 2>/dev/null || sha256sum "$game/sys/main.dol")"; sum="${sum%% *}"
version="$(grep -l "^sha256 $sum\$" "$root"/game/regions/*.map 2>/dev/null | head -n 1 | xargs -I{} basename {} .map || true)"
if [ -n "$version" ]; then
  echo "   main.dol: $version as sold"
elif [ -f "$game/sys/boot.bin" ]; then
  echo "   main.dol: not one of the known versions as sold; boot.bin will say which version"
else
  fail "main.dol is not a known version of the game, and there is no sys/boot.bin with it to say which: put sys/boot.bin in the tar too"
fi

# 5. Recompile into game/code. Its own report (counts, version, time) is printed; the one path of
# the game's files it could print is under the masked work folder.
echo "== sb4 recompile"
(cd "$root" && "$SB4_BIN" recompile "$game" --out game/code)
[ -f "$root/game/code/table/Cargo.toml" ] || fail "sb4 recompile ended without game/code/table/Cargo.toml"
echo "== game/code made; the game's program and the work folder are removed now"
