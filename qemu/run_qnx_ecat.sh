#!/usr/bin/env bash
# Boot the QNX SDP 8.0 Quick Start Target Image (QSTI) for QEMU with an extra
# NIC wired to the virtual EtherCAT segment (sim/ecatsim.py).
#
#   NIC 0 (vtnet0): normal networking, SSH forwarded to localhost:2222
#   NIC 1 (vtnet1): the EtherCAT "cable" - every Ethernet frame the guest sends
#                   on it becomes one UDP datagram to ecatsim, and back.
#
# Usage:
#   python3 sim/ecatsim.py --listen 127.0.0.1:6001 --slaves io,axis,axis &
#   qemu/run_qnx_ecat.sh [QSTI_DIR]
#
# QSTI_DIR is the unpacked QSTI folder that contains output/ifs.bin and
# output/disk-qemu.vmdk (default: ~/qnx800/images/qemu/qemu).
#
# Environment knobs:
#   SMP=4 MEM=4G           guest CPUs / RAM
#   SIM_PORT=6001          ecatsim UDP port
#   QEMU_ECAT_PORT=6000    local UDP port QEMU uses for the EtherCAT NIC
#   SSH_PORT=2222          host port forwarded to guest port 22
#   GUI=1                  open the QNX screen instead of a serial console only
#   ACCEL=kvm|hvf|tcg      override accelerator detection
#   QEMU=qemu-system-x86_64
set -euo pipefail
QSTI_DIR="${1:-$HOME/qnx800/images/qemu/qemu}"
QEMU="${QEMU:-qemu-system-x86_64}"
SMP="${SMP:-4}"
MEM="${MEM:-4G}"
SIM_PORT="${SIM_PORT:-6001}"
QEMU_ECAT_PORT="${QEMU_ECAT_PORT:-6000}"
SSH_PORT="${SSH_PORT:-2222}"

IFS_BIN="$QSTI_DIR/output/ifs.bin"
DISK="$QSTI_DIR/output/disk-qemu.vmdk"
for f in "$IFS_BIN" "$DISK"; do
  [ -f "$f" ] || { echo "error: $f not found (unpack the QSTI first, see RUNBOOK)" >&2; exit 1; }
done

if [ -z "${ACCEL:-}" ]; then
  if [ -w /dev/kvm ]; then ACCEL=kvm; else ACCEL=tcg; fi
fi
case "$ACCEL" in
  kvm) ACCEL_ARGS=(-enable-kvm -cpu host) ;;
  hvf) ACCEL_ARGS=(-accel hvf -cpu host) ;;
  *)   ACCEL_ARGS=(-accel tcg,thread=multi -cpu max) ;;
esac

if [ "${GUI:-0}" = 1 ]; then
  DISPLAY_ARGS=(-device virtio-vga -display default)
else
  DISPLAY_ARGS=(-vga none -nographic)
fi

# -netdev dgram needs QEMU >= 7.2; older QEMU (e.g. Ubuntu 20.04's 4.2) has the
# equivalent "socket,udp=" backend with the same one-frame-per-datagram framing.
if "$QEMU" -netdev help 2>/dev/null | grep -qx dgram; then
  ECAT_NETDEV="dgram,id=ecat0,local.type=inet,local.host=127.0.0.1,local.port=$QEMU_ECAT_PORT,remote.type=inet,remote.host=127.0.0.1,remote.port=$SIM_PORT"
else
  ECAT_NETDEV="socket,id=ecat0,udp=127.0.0.1:$SIM_PORT,localaddr=127.0.0.1:$QEMU_ECAT_PORT"
fi

echo "QNX QSTI: $QSTI_DIR  accel=$ACCEL  ssh: localhost:$SSH_PORT  EtherCAT NIC -> udp 127.0.0.1:$SIM_PORT"
exec "$QEMU" "${ACCEL_ARGS[@]}" -smp "$SMP" -m "$MEM" \
  -kernel "$IFS_BIN" \
  -drive file="$DISK",if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:"$SSH_PORT"-:22 \
  -device virtio-net-pci,netdev=net0,mac=52:54:00:91:01:ea \
  -netdev "$ECAT_NETDEV" \
  -device virtio-net-pci,netdev=ecat0,mac=52:54:00:ec:a7:01 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -serial mon:stdio "${DISPLAY_ARGS[@]}"
