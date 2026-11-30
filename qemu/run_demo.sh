#!/usr/bin/env bash
# One command: boot the QNX 8.0 QSTI, run qemu/demo_session.txt on its serial
# console against the virtual EtherCAT segment, and collect the results.
#
#   qemu/run_demo.sh <QSTI_DIR> [out_dir]      (default out_dir: build/qemu-run)
#
# Needs: scripts/build_qnx.sh x86_64 done, qemu-system-x86_64, python3.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
QSTI="${1:?usage: qemu/run_demo.sh <QSTI_DIR> [out_dir]}"
OUT="${2:-$ROOT/build/qemu-run}"
BIN="$ROOT/build/qnx-x86_64/install/bin"
mkdir -p "$OUT/serve"
cp "$BIN/slaveinfo" "$BIN/ecat_rt_demo" "$ROOT/qemu/target_demo.sh" "$OUT/serve/"

python3 "$ROOT/qemu/fileserve.py" "$OUT/serve" & FS=$!
python3 -u "$ROOT/sim/ecatsim.py" --listen 127.0.0.1:6001 --slaves io,axis,axis --status 0.5 \
  > "$OUT/ecatsim.log" 2>&1 & SIM=$!
trap 'kill $FS $SIM 2>/dev/null || true' EXIT
sleep 1
python3 "$ROOT/qemu/serial_session.py" "$QSTI" "$ROOT/qemu/demo_session.txt" "$OUT/session.jsonl" \
  | tee "$OUT/console.txt"
echo "results: $OUT/serve/upload  (plot: python3 tools/plot_trace.py <csv>)"
ls -l "$OUT/serve/upload"
