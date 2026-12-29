#!/usr/bin/env bash
# Build snmalloc 0.7.6 LD_PRELOAD shims from sources/snmalloc (bundled upstream source).
# Output: extern/sn/release/libsnmallocshim.so (+ libsnmallocshim-checks.so kept in build dir)
# Usage: bash pm-local/build-sn.sh
# Env: BUILD (default <mimalloc-bench>/.build), CXX/CC (default clang++/clang if available, else g++/gcc)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD=${BUILD:-$ROOT/.build}
SRC="$BUILD/src/sn"
DST="$ROOT/extern/sn/release"

if command -v clang++ >/dev/null 2>&1; then
  export CXX=${CXX:-clang++} CC=${CC:-clang}
else
  export CXX=${CXX:-g++} CC=${CC:-gcc}
fi

rm -rf "$SRC"
mkdir -p "$BUILD/src" "$SRC" "$DST"
cp -a "$ROOT/sources/snmalloc/." "$SRC/"
cd "$SRC"
mkdir -p release && cd release
cmake -G Ninja .. -DCMAKE_BUILD_TYPE=Release -DSNMALLOC_CLEANUP=CXX11_DESTRUCTORS
ninja libsnmallocshim.so libsnmallocshim-checks.so
ls -l libsnmallocshim*
cp -L libsnmallocshim.so "$DST/libsnmallocshim.so"
cp -L libsnmallocshim-checks.so "$DST/libsnmallocshim-checks.so"
echo "sn: 0.7.6 (commit f126f1c), https://github.com/microsoft/snmalloc" > "$DST/version.txt"
echo "SN_BUILD_OK"
