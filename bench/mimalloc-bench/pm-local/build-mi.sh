#!/usr/bin/env bash
# Build mimalloc 2.5.2 from sources/mimalloc (bundled upstream source).
# Output: extern/mi/out/release/libmimalloc.so
# Usage: bash pm-local/build-mi.sh
# Env: BUILD (default <mimalloc-bench>/.build)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD=${BUILD:-$ROOT/.build}
SRC="$BUILD/src/mimalloc"
BLD="$BUILD/mi"
DST="$ROOT/extern/mi/out/release"

rm -rf "$SRC" "$BLD"
mkdir -p "$BUILD/src" "$DST"
cp -a "$ROOT/sources/mimalloc/." "$SRC/"
cmake -S "$SRC" -B "$BLD/out/release" -DCMAKE_BUILD_TYPE=Release -DMI_INSTALL_TOPLEVEL=OFF
cmake --build "$BLD/out/release" --parallel "$(nproc)"
ls -l "$BLD/out/release"/libmimalloc.so*
cp -L "$BLD/out/release/libmimalloc.so" "$DST/libmimalloc.so"
echo "mi: 2.5.2 (MI_MALLOC_VERSION 20502), https://github.com/microsoft/mimalloc" > "$DST/version.txt"
echo "MI_BUILD_OK"
