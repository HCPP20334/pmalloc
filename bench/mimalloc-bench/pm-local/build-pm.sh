#!/usr/bin/env bash
# Build the pmalloc LD_PRELOAD shim (libpmalloc.so) and run the sanity test.
# Usage: bash pm-local/build-pm.sh
# Env: CXX (default g++), BUILD (default <mimalloc-bench>/.build), OUT (default pm-local/libpmalloc.so)
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$(cd .. && pwd)"
CXX=${CXX:-g++}
OUT=${OUT:-$ROOT/pm-local/libpmalloc.so}
BUILD=${BUILD:-$ROOT/.build}

# Prefer the pmalloc header from the repository (bench/mimalloc-bench/pm-local -> repo root),
# fall back to the bundled copy in extern/pm for standalone use.
HDR_DIR="$ROOT/extern/pm"
if [ -f "$ROOT/../../src/pmalloc_posix.hpp" ]; then
  HDR_DIR="$ROOT/../../src"
fi

echo "[*] C++ compiler: $($CXX --version | head -1)"
echo "[*] pmalloc header: $(cd "$HDR_DIR" && pwd)/pmalloc_posix.hpp"
$CXX -std=c++20 -O3 -g -fPIC -shared -fvisibility=hidden -pthread \
  -I"$HDR_DIR" pm_allocator.cpp -o "$OUT" -ldl
ls -l "$OUT"

mkdir -p "$BUILD/pm-shim"
$CXX -std=c++20 -O2 -g -pthread shim_test.cpp -o "$BUILD/pm-shim/shim_test" -ldl
LD_PRELOAD="$OUT" "$BUILD/pm-shim/shim_test"
echo "PM_SHIM_OK"
