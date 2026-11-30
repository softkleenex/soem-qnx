#!/usr/bin/env bash
# Build SOEM + the QNX port + ecat_rt_demo for the *host* (Linux or macOS),
# using the very same port sources that run on QNX. Used for the regression
# tests against the virtual EtherCAT segment (sim/ecatsim.py).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
B="$ROOT/build/host"
"$ROOT/scripts/fetch_upstream.sh" "$ROOT/_work/SOEM"
GEN=()
command -v ninja >/dev/null && GEN=(-G Ninja)
cmake -S "$ROOT/_work/SOEM" -B "$B/soem" "${GEN[@]}" \
  -DSOEM_PLATFORM=QNX -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DCMAKE_INSTALL_PREFIX="$B/install"
cmake --build "$B/soem"
cmake --install "$B/soem" >/dev/null
cmake -S "$ROOT/apps/ecat_rt_demo" -B "$B/demo" "${GEN[@]}" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
  -Dsoem_DIR="$B/install/cmake" -DCMAKE_INSTALL_PREFIX="$B/install"
cmake --build "$B/demo"
cmake --install "$B/demo" >/dev/null
echo "host build ready: $B/install/bin"
