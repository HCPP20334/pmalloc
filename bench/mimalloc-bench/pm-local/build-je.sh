#!/usr/bin/env bash
# Build jemalloc 5.4.0 from sources/je (bundled upstream source, no .git).
# Output: extern/je/lib/libjemalloc.so
# Usage: bash pm-local/build-je.sh
# Env: BUILD (default <mimalloc-bench>/.build), CC/CXX (default system gcc/g++)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD=${BUILD:-$ROOT/.build}
SRC="$BUILD/src/je"
DST="$ROOT/extern/je"

rm -rf "$SRC"
mkdir -p "$BUILD/src" "$DST/lib"
cp -a "$ROOT/sources/je" "$SRC"
cd "$SRC"

# same fix as mimalloc-bench build-bench-env.sh for newer libstdc++
if grep -q 'std::__throw_bad_alloc' src/jemalloc_cpp.cpp; then
  sed -i 's/std::__throw_bad_alloc();/throw std::bad_alloc();/g' src/jemalloc_cpp.cpp
fi
./autogen.sh --enable-doc=no --enable-static=no --disable-stats
make -j"$(nproc)" build_lib_shared
ls -l lib/libjemalloc.so*
cp -L lib/libjemalloc.so "$DST/lib/libjemalloc.so"
echo "je: 5.4.0 (commit 7a34f18), https://github.com/jemalloc/jemalloc" > "$DST/version.txt"
echo "JE_BUILD_OK"
