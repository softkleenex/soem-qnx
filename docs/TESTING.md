# Testing

The port is tested at three levels, from "no QNX needed" up to the QNX 8.0 target.

| Level | What it proves | How |
|---|---|---|
| 1. Host E2E (CI) | SOEM + this port (`osal/qnx`, `oshw/qnx` UDP transport) configure and run a segment; the simulator is correct | `tests/run_host_tests.sh` on Linux and macOS |
| 2. BPF on FreeBSD | the `/dev/bpf` transport works on a real BSD stack (io-sock is ported from FreeBSD) through a QEMU `-netdev dgram` NIC | FreeBSD 14.4 VM, procedure below |
| 3. QNX 8.0 target | the cross-compiled binaries run on QNX 8.0 over io-sock BPF | QSTI in QEMU, `qemu/target_demo.sh` |

## 1. Host end-to-end tests

```bash
tests/run_host_tests.sh
```

1. `sim/test_ecatsim.py`: 16 unit tests of the simulator (addressing, WKC rules,
   SII, AL state machine incl. error/ack and SM checks, LRW loopback, bit-level
   FMMU, axis dynamics, loss injection).
2. `slaveinfo udp:127.0.0.1:<port> -map`: 3 slaves found, expected WKC 9, SII names and PDOs decoded.
3. `simple_ng`: INIT → PRE-OP → SAFE-OP → OP, WKC 6.
4. `ecat_rt_demo -d 3`: 3000 cycles at 1 kHz, I/O loopback 0 mismatches, WKC errors ≤ 0.5 % (the host OS is not real-time).
5. Fault injection (`ecatsim --loss 0.02`): lost frames are counted as WKC errors and the demo exits non-zero.

Results (2026-11-30):

| Host | Compiler | Result |
|---|---|---|
| macOS 27, Apple M4 Pro | Apple clang, `-Werror` | ALL HOST TESTS PASSED |
| Ubuntu 24.04 (Docker, arm64) | gcc 13.3, `-Werror` | ALL HOST TESTS PASSED |

Sample `ecat_rt_demo` report on the macOS host (udp transport, not real-time):

```
wake-up latency  min    3.0  avg  106.7  p99    123  p99.9    140  max   197.0 us
frame round-trip min   31.0  avg   61.6  p99    199  p99.9    609  max  1869.0 us
overruns 4   WKC errors 0 (expected WKC 9)
I/O loopback     5999 checked, 0 mismatches
```

## 2. BPF transport on FreeBSD 14.4

Procedure (all on an Apple Silicon Mac, no root needed):

```bash
python3 sim/ecatsim.py --listen 127.0.0.1:6001 --slaves io,axis,axis
qemu-system-aarch64 -M virt -accel hvf -cpu host -smp 4 -m 2G \
  -drive if=pflash,format=raw,file=code.fd,readonly=on -drive if=pflash,format=raw,file=vars.fd \
  -drive if=virtio,format=qcow2,file=FreeBSD-14.4-RELEASE-arm64-aarch64-ufs.qcow2 \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
  -netdev dgram,id=ecat0,local.type=inet,local.host=127.0.0.1,local.port=6000,remote.type=inet,remote.host=127.0.0.1,remote.port=6001 \
  -device virtio-net-pci,netdev=ecat0,mac=52:54:00:ec:a7:01 -nographic
# in the guest (root): pkg install cmake-core ninja; build with -DSOEM_PLATFORM=QNX, then
ifconfig vtnet1 up
rawping vtnet1 20 20000
slaveinfo vtnet1 -map
ecat_rt_demo vtnet1 -d 10
```

Results (2026-11-30, FreeBSD 14.4-RELEASE arm64 guest, 4 vCPU, hvf, on an M4 Pro Mac):

- SOEM + this port built natively in the guest with `-Werror` (base system clang); the BPF path is active (`__FreeBSD__`).
- `slaveinfo vtnet1 -map`: **3 slaves found and configured, calculated workcounter 9**, SII names and
  PDO mappings decoded ([full output](results/freebsd14_slaveinfo.txt)).
- `ecat_rt_demo vtnet1 -d 10`: all slaves OPERATIONAL, **10000 cycles, I/O loopback 9970 checked / 0 mismatches**
  ([output](results/freebsd14_ecat_rt_demo.txt), [trace](results/freebsd14_bpf_trace.csv), [plot](results/freebsd14_bpf_trace.svg)).

```
wake-up latency  min    7.3  avg   71.5  p99    119  p99.9   2557  max 11461.7 us
frame round-trip min   84.9  avg  187.0  p99    466  p99.9   2906  max 12868.0 us
overruns 171   WKC errors 17 (expected WKC 9)
I/O loopback     9970 checked, 0 mismatches
```

FreeBSD is a general-purpose OS and here it runs as a VM guest on a laptop. The
millisecond-scale tail (p99.9 ≈ 2.6 ms, max 11 ms) and the 17 late frames
(0.17 %) come from that environment, not from the transport. Every late frame
was detected through the working counter, none was silently accepted, and
every frame that did return carried the correct I/O data. This is the
baseline the QNX 8.0 run is compared against.

Found while doing this: `examples/rawping` did not enable `BIOCPROMISC`. The
echo peer answered every frame, but the guest NIC dropped the replies, which
are unicast to the made-up MAC. Fixed, and the codelab now explains it. The
SOEM driver was not affected: it always enables promiscuous mode.

## 3. QNX OS 8.0 (QSTI, QEMU x86_64)

See README "Run on QNX 8.0 in QEMU". Results: _pending (requires QNX SDP 8.0 license)_
