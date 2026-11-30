#!/bin/sh
# Run on the QNX target (as root) to execute the full demo on the EtherCAT NIC.
#
#   ./target_demo.sh [ifname] [seconds]      default: vtnet1 10
#
# Copy this script plus slaveinfo and ecat_rt_demo from
# build/qnx-<arch>/install/bin to the target first, e.g.
#   scp -P 2222 build/qnx-x86_64/install/bin/{slaveinfo,ecat_rt_demo} qemu/target_demo.sh root@localhost:/tmp/
IF="${1:-vtnet1}"
SECS="${2:-10}"
HERE="$(dirname "$0")"

echo "### QNX target: $(uname -a)"
echo "### bringing $IF up (no IP needed: EtherCAT is raw Ethernet)"
ifconfig "$IF" up || exit 1
ifconfig "$IF"

echo "### slaveinfo on $IF"
"$HERE/slaveinfo" "$IF" -map || exit 1

echo "### ecat_rt_demo: ${SECS}s at 1 kHz, SCHED_FIFO 60"
"$HERE/ecat_rt_demo" "$IF" -d "$SECS" -p 60 -o /tmp/ecat_trace.csv
