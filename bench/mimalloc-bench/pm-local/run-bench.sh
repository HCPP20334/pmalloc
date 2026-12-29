#!/usr/bin/env bash
# Run mimalloc-bench from the repository folder.
# pmalloc is added as external allocator `pm`; built-in allocators: je sn tcg mi sys.
# Usage: bash pm-local/run-bench.sh
# Env:
#   TAG=final       results saved to pm-local/results-<TAG>.csv (default: run)
#   REPS=3          repeats of the full suite (-r) (default: 3)
#   TESTREP=1       repeats of each test (-n) (default: 1)
#   ALLOCS="je sn tcg mi sys"   built-in allocators passed to bench.sh (pm is always added)
#   TESTS="cfrac ..."           test names passed to bench.sh (default: 15 tests -> 19 rows)
#   TIMEOUT=300     per-test timeout seconds (-T)
#   PM_LIB=...      path to pmalloc LD_PRELOAD shim (default: pm-local/libpmalloc.so)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT/out/bench"

TAG=${TAG:-run}
REPS=${REPS:-3}
TESTREP=${TESTREP:-1}
ALLOCS=${ALLOCS:-"je sn tcg mi sys"}
TESTS=${TESTS:-"cfrac espresso barnes larson larson-sized alloc-test cscratch cthrash xmalloc-test malloc-large mstress mleak rptest glibc-simple glibc-thread"}
TIMEOUT=${TIMEOUT:-300}
PM_LIB=${PM_LIB:-$ROOT/pm-local/libpmalloc.so}

if [ ! -f "$PM_LIB" ]; then
  echo "error: missing $PM_LIB (run: bash pm-local/build-pm.sh)" >&2
  exit 1
fi
if [ ! -x "$ROOT/bench.sh" ]; then
  echo "error: missing $ROOT/bench.sh" >&2
  exit 1
fi

EXTERNAL=$(mktemp)
trap 'rm -f "$EXTERNAL"' EXIT
echo "pm $PM_LIB" > "$EXTERNAL"

rm -f benchres.csv
echo "[*] TAG=$TAG REPS=$REPS TESTREP=$TESTREP TIMEOUT=$TIMEOUT"
echo "[*] ALLOCS=$ALLOCS (+ pm external: $PM_LIB)"
echo "[*] TESTS=$TESTS"

"$ROOT/bench.sh" --external="$EXTERNAL" -r="$REPS" -n="$TESTREP" -T="$TIMEOUT" $ALLOCS $TESTS
cp -f benchres.csv "$ROOT/pm-local/results-$TAG.csv"
echo "[*] saved $ROOT/pm-local/results-$TAG.csv"
