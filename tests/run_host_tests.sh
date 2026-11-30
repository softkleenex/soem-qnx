#!/usr/bin/env bash
# Host-side regression tests for the QNX port of SOEM.
#
# Builds the port for the host (scripts/build_host.sh), then runs the real
# SOEM tools and ecat_rt_demo against the virtual EtherCAT segment through the
# port's udp: transport. Exits non-zero on the first failure.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/build/host/install/bin"
PORT="${ECATSIM_PORT:-6101}"
LOG="$(mktemp -d)"
SIM_PID=""

cleanup() {
  if [ -n "$SIM_PID" ]; then kill "$SIM_PID" 2>/dev/null || true; wait "$SIM_PID" 2>/dev/null || true; SIM_PID=""; fi
}
trap cleanup EXIT

start_sim() {
  cleanup
  python3 -I "$ROOT/sim/ecatsim.py" --listen "127.0.0.1:$PORT" --status 0 "$@" >"$LOG/sim.log" 2>&1 &
  SIM_PID=$!
  sleep 0.5
}
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; echo "--- output:"; cat "$LOG/out.txt"; exit 1; }

[ "${SKIP_BUILD:-0}" = 1 ] || "$ROOT/scripts/build_host.sh" >"$LOG/build.txt" 2>&1 || { cat "$LOG/build.txt"; exit 1; }

echo "== simulator unit tests"
python3 -I "$ROOT/sim/test_ecatsim.py" >"$LOG/out.txt" 2>&1 || fail "sim unit tests"
pass "sim unit tests ($(grep -o 'Ran [0-9]* tests' "$LOG/out.txt"))"

echo "== slaveinfo: enumeration, SII, PDO mapping"
start_sim --slaves io,axis,axis
"$BIN/slaveinfo" "udp:127.0.0.1:$PORT" -map >"$LOG/out.txt" 2>&1 || true
grep -q "3 slaves found and configured" "$LOG/out.txt" || fail "slaveinfo did not find 3 slaves"
grep -q "Calculated workcounter 9" "$LOG/out.txt" || fail "unexpected workcounter"
grep -q "Name:SimAxis velocity drive" "$LOG/out.txt" || fail "SII name not read"
grep -q "0x606C:0x00 0x20 INTEGER32    Velocity actual" "$LOG/out.txt" || fail "SII PDO not decoded"
pass "slaveinfo"

echo "== simple_ng: INIT -> PRE-OP -> SAFE-OP -> OP"
start_sim --slaves io,axis
"$BIN/simple_ng" "udp:127.0.0.1:$PORT" >"$LOG/out.txt" 2>&1 &
NG_PID=$!
sleep 3; kill "$NG_PID" 2>/dev/null || true; wait "$NG_PID" 2>/dev/null || true
grep -q "all slaves are now operational" "$LOG/out.txt" || fail "simple_ng did not reach OP"
grep -q "WKC 6" "$LOG/out.txt" || fail "simple_ng WKC"
pass "simple_ng"

echo "== ecat_rt_demo: 1 kHz loop, I/O loopback, 2-axis tracking"
start_sim --slaves io,axis,axis
"$BIN/ecat_rt_demo" "udp:127.0.0.1:$PORT" -d 3 -q >"$LOG/out.txt" 2>&1 || true
grep -q "=== ecat_rt_demo report: 3000 cycles" "$LOG/out.txt" || fail "ecat_rt_demo did not complete 3000 cycles"
# A general-purpose host OS can occasionally deliver a frame later than SOEM's
# 2 ms timeout; tolerate up to 0.5% here (the QNX target run expects 0).
WKCERR="$(sed -n 's/.*WKC errors \([0-9]*\).*/\1/p' "$LOG/out.txt")"
[ -n "$WKCERR" ] && [ "$WKCERR" -le 15 ] || fail "too many WKC errors: $WKCERR"
grep -Eq "I/O loopback +[0-9]+ checked, 0 mismatches" "$LOG/out.txt" || fail "loopback mismatches"
grep "wake-up latency\|frame round-trip\|axis tracking" "$LOG/out.txt"
pass "ecat_rt_demo"

echo "== fault injection: 2% frame loss must be detected, not hidden"
start_sim --slaves io,axis --loss 0.02 --seed 7
"$BIN/ecat_rt_demo" "udp:127.0.0.1:$PORT" -d 2 -q >"$LOG/out.txt" 2>&1 && fail "loss was not reported"
grep -Eq "WKC errors [1-9]" "$LOG/out.txt" || fail "WKC errors not counted"
grep "WKC errors" "$LOG/out.txt"
pass "fault injection"

echo "ALL HOST TESTS PASSED"
