#!/usr/bin/env bash
# Build pmalloc shim, benchmark binaries and all allocator libraries from bundled sources.
# Usage: bash pm-local/build-all.sh [--skip-tc] [--skip-bench] [--pm-only]
# Env: BUILD (default <mimalloc-bench>/.build), TC_PROXY (optional proxy for Bazel)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SKIP_TC=0
SKIP_BENCH=0
PM_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --skip-tc) SKIP_TC=1 ;;
    --skip-bench) SKIP_BENCH=1 ;;
    --pm-only) PM_ONLY=1 ;;
    -h|--help) sed -n '2,6p' "$0"; exit 0 ;;
    *) echo "unknown argument: $arg" >&2; exit 2 ;;
  esac
done

bash "$HERE/build-pm.sh"
if [ "$PM_ONLY" = 1 ]; then echo "PM_ONLY_DONE"; exit 0; fi
if [ "$SKIP_BENCH" != 1 ]; then bash "$HERE/build-bench.sh"; fi
bash "$HERE/build-je.sh"
bash "$HERE/build-sn.sh"
bash "$HERE/build-mi.sh"
if [ "$SKIP_TC" != 1 ]; then bash "$HERE/build-tc.sh"; fi
echo "ALL_BUILT"
