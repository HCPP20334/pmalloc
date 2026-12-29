#!/usr/bin/env bash
# Build Google tcmalloc from sources/tcmalloc as a shared library with Bazel,
# mimicking mimalloc-bench's `tcg` target (cc_binary linkshared=1 deps=:tcmalloc).
# Output: extern/tcg/bazel-bin/tcmalloc/libtcmalloc.so
# Usage: bash pm-local/build-tc.sh
# Env: BUILD (default <mimalloc-bench>/.build), BAZEL (default <BUILD>/bin/bazel),
#      TC_JOBS (default nproc), TC_PROXY (optional http(s) proxy URL), BAZEL_VERSION (default 9.3.1)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD=${BUILD:-$ROOT/.build}
BAZEL_VERSION=${BAZEL_VERSION:-9.3.1}
BAZEL=${BAZEL:-$BUILD/bin/bazel}

if [ ! -x "$BAZEL" ]; then
  mkdir -p "$(dirname "$BAZEL")"
  echo "[*] downloading bazel $BAZEL_VERSION -> $BAZEL"
  curl -fsSL --retry 5 --retry-delay 2 -o "$BAZEL.tmp" \
    "https://releases.bazel.build/${BAZEL_VERSION}/release/bazel-${BAZEL_VERSION}-linux-x86_64"
  chmod +x "$BAZEL.tmp"
  mv "$BAZEL.tmp" "$BAZEL"
fi

if [ -n "${TC_PROXY:-}" ]; then
  export http_proxy="$TC_PROXY" https_proxy="$TC_PROXY" HTTP_PROXY="$TC_PROXY" HTTPS_PROXY="$TC_PROXY"
  export NO_PROXY="${NO_PROXY:-127.0.0.1,localhost,::1}" no_proxy="${NO_PROXY:-127.0.0.1,localhost,::1}"
fi

"$BAZEL" --version
SRC="$BUILD/src/tcmalloc"
if [ ! -f "$SRC/MODULE.bazel" ]; then
  echo "[*] copying bundled tcmalloc source -> $SRC"
  rm -rf "$SRC"
  mkdir -p "$SRC"
  cp -a "$ROOT/sources/tcmalloc/." "$SRC/"
fi
cd "$SRC"

if ! grep -q 'name = "libtcmalloc.so"' tcmalloc/BUILD; then
  echo "[*] adding shared library target to tcmalloc/BUILD"
  cat >> tcmalloc/BUILD <<'EOF'

cc_binary(
    name = "libtcmalloc.so",
    linkshared = 1,
    deps = [":tcmalloc"],
)
EOF
fi

ok=0
for attempt in 1 2 3 4; do
  echo "[*] bazel build attempt $attempt (jobs=${TC_JOBS:-$(nproc)})"
  if "$BAZEL" build -c opt --jobs="${TC_JOBS:-$(nproc)}" \
      --http_timeout_scaling=5.0 --experimental_scale_timeouts=3.0 \
      --experimental_repository_downloader_retries=10 \
      //tcmalloc:libtcmalloc.so; then
    ok=1
    break
  fi
  echo "[!] attempt $attempt failed"
  sleep 5
done
if [ "$ok" != 1 ]; then
  echo "TCG_BUILD_FAILED"
  exit 1
fi

ls -l bazel-bin/tcmalloc/libtcmalloc.so
DST="$ROOT/extern/tcg/bazel-bin/tcmalloc"
mkdir -p "$DST"
cp -L bazel-bin/tcmalloc/libtcmalloc.so "$DST/libtcmalloc.so"
echo "tcg: Google tcmalloc 9bab4db5 (bundled source), Bazel $BAZEL_VERSION -c opt, linkshared=1, https://github.com/google/tcmalloc" > "$DST/version.txt"
echo "TCG_BUILD_OK"
