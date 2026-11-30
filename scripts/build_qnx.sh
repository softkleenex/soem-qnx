#!/usr/bin/env bash
# Cross-compile SOEM (QNX port) + ecat_rt_demo for QNX OS 8.0.
#
#   source ~/qnx800/qnxsdp-env.sh
#   scripts/build_qnx.sh [x86_64|aarch64le ...]     (default: x86_64 aarch64le)
#
# Output: build/qnx-<arch>/install/{bin,lib,include}
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ -z "${QNX_HOST:-}" ] || [ -z "${QNX_TARGET:-}" ]; then
  echo "error: source qnxsdp-env.sh from your QNX SDP 8.0 installation first" >&2
  exit 1
fi
command -v qcc >/dev/null || { echo "error: qcc not in PATH" >&2; exit 1; }
ARCHES=("$@")
[ ${#ARCHES[@]} -eq 0 ] && ARCHES=(x86_64 aarch64le)

"$ROOT/scripts/fetch_upstream.sh" "$ROOT/_work/SOEM"
GEN=()
command -v ninja >/dev/null && GEN=(-G Ninja)
for arch in "${ARCHES[@]}"; do
  B="$ROOT/build/qnx-$arch"
  echo "=== QNX 8.0 / $arch ==="
  cmake -S "$ROOT/_work/SOEM" -B "$B/soem" "${GEN[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/qnx.nto.toolchain.cmake" -DQNX_ARCH="$arch" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
    -DCMAKE_INSTALL_PREFIX="$B/install"
  cmake --build "$B/soem"
  cmake --install "$B/soem" >/dev/null
  cmake -S "$ROOT/apps/ecat_rt_demo" -B "$B/demo" "${GEN[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/qnx.nto.toolchain.cmake" -DQNX_ARCH="$arch" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
    -Dsoem_DIR="$B/install/cmake" -DCMAKE_INSTALL_PREFIX="$B/install"
  cmake --build "$B/demo"
  cmake --install "$B/demo" >/dev/null
  echo "--- $B/install/bin:"
  ls "$B/install/bin"
  if command -v file >/dev/null; then file "$B/install/bin/ecat_rt_demo"; fi
done
