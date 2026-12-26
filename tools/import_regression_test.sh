#!/usr/bin/env bash
# Standalone, disc-free tests; requires C++20 compiler and libzstd development files.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/src"
cp "$root/src/launcher.cpp" "$root/src/launcher.hpp" "$tmp/src/"
# Exercise the complete importer with synthetic bytes by changing only the
# expected fixture digest in a disposable header. Production sources stay intact.
python3 - "$tmp/src/launcher.hpp" <<'PY'
import hashlib
import pathlib
import sys
p = pathlib.Path(sys.argv[1])
p.write_text(p.read_text().replace(
    "7d79810889824edd01c4ff02624713060a69818c",
    hashlib.sha1(bytes(256)).hexdigest()))
PY
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pthread ${CXXFLAGS:-} \
    -I"$tmp/src" -I"$root/src" -I"$root/runtime" \
    "$root/tools/import_regression_test.cpp" "$tmp/src/launcher.cpp" \
    "$root/src/disc_image.cpp" "$root/runtime/critical.cpp" \
    "$root/runtime/dol.cpp" -lzstd -o "$tmp/import-test"
"$tmp/import-test" "$tmp/data"
