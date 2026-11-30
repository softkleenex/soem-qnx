#!/usr/bin/env bash
# Fetch upstream SOEM at the pinned commit and apply the QNX port on top.
#
#   scripts/fetch_upstream.sh [dest]      (default: _work/SOEM)
#
# The result is a normal SOEM source tree with:
#   - osal/qnx, oshw/qnx, cmake/QNX.cmake  (copied from port/)
#   - patches/*.patch applied              (small, upstreamable changes)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-$ROOT/_work/SOEM}"
URL="$(sed -n 's/^url=//p' "$ROOT/UPSTREAM")"
COMMIT="$(sed -n 's/^commit=//p' "$ROOT/UPSTREAM")"

if [ ! -d "$DEST/.git" ]; then
  mkdir -p "$(dirname "$DEST")"
  git clone --quiet "$URL" "$DEST"
fi
cd "$DEST"
git fetch --quiet origin "$COMMIT" 2>/dev/null || true
# Reset tracked files to the pinned commit (only inside the scratch clone).
git checkout --quiet --force "$COMMIT"
for p in "$ROOT"/patches/*.patch; do
  [ -e "$p" ] || continue
  git apply --whitespace=nowarn "$p"
  echo "applied $(basename "$p")"
done
mkdir -p osal/qnx oshw/qnx
cp "$ROOT"/port/osal/qnx/* osal/qnx/
cp "$ROOT"/port/oshw/qnx/* oshw/qnx/
cp "$ROOT"/port/cmake/QNX.cmake cmake/QNX.cmake
echo "SOEM $COMMIT + QNX port ready in $DEST"
