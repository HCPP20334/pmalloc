#!/usr/bin/env bash
# Build mimalloc-bench benchmark binaries from the bundled bench/ sources.
# sh6bench/sh8bench need sources from microquill.com; targets are skipped if absent.
# Usage: bash pm-local/build-bench.sh
# Env: BUILD (default <mimalloc-bench>/.build), CC/CXX (default cmake picks system compilers)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD=${BUILD:-$ROOT/.build}
BSRC="$BUILD/bench-src"
BBUILD="$BUILD/bench-build"
OUT="$ROOT/out/bench"

rm -rf "$BSRC" "$BBUILD"
mkdir -p "$BSRC" "$BBUILD" "$OUT"
cp -a "$ROOT/bench/." "$BSRC/"

python3 - "$BSRC/CMakeLists.txt" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = """if(NOT APPLE)
  add_executable(sh6bench shbench/sh6bench-new.c)
  target_compile_definitions(sh6bench PRIVATE BENCH=1 SYS_MULTI_THREAD=1)
  target_link_libraries(sh6bench pthread)

  add_executable(sh8bench shbench/sh8bench-new.c)
  target_compile_definitions(sh8bench PRIVATE BENCH=1 SYS_MULTI_THREAD=1)
  target_link_libraries(sh8bench pthread)
endif()
"""
new = """if(NOT APPLE)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shbench/sh6bench-new.c")
    add_executable(sh6bench shbench/sh6bench-new.c)
    target_compile_definitions(sh6bench PRIVATE BENCH=1 SYS_MULTI_THREAD=1)
    target_link_libraries(sh6bench pthread)
  else()
    message(STATUS "shbench sources missing: skipping sh6bench")
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shbench/sh8bench-new.c")
    add_executable(sh8bench shbench/sh8bench-new.c)
    target_compile_definitions(sh8bench PRIVATE BENCH=1 SYS_MULTI_THREAD=1)
    target_link_libraries(sh8bench pthread)
  else()
    message(STATUS "shbench sources missing: skipping sh8bench")
  endif()
endif()
"""
assert old in s, "shbench block not found in bench/CMakeLists.txt"
s = s.replace(old, new)
open(p, "w").write(s)
print("[*] patched shbench targets to optional")
PY

cmake -S "$BSRC" -B "$BBUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BBUILD" --parallel "$(nproc)"
echo "--- built targets ---"
find "$BBUILD" -maxdepth 2 -type f -executable -printf '%f\n' | sort

for f in cfrac espresso barnes larson larson-sized alloc-test cache-scratch cache-thrash \
         xmalloc-test malloc-large mstress mleak rptest glibc-simple glibc-thread security; do
  if [ -f "$BBUILD/$f" ]; then cp -f "$BBUILD/$f" "$OUT/$f"; fi
done
if [ -d "$BBUILD/security" ]; then
  mkdir -p "$OUT/security"
  find "$BBUILD/security" -maxdepth 1 -type f -executable -exec cp -f {} "$OUT/security/" \;
fi
ls -la "$OUT" | head -30
echo "BENCH_BUILD_OK"
