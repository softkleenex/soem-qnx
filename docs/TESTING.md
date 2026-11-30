# Testing

The port is tested at three levels, from "no QNX needed" up to the QNX 8.0 target.

| Level | What it proves | How |
|---|---|---|
| 1. Host E2E (CI) | SOEM + this port (`osal/qnx`, `oshw/qnx` UDP transport) configure and run a segment; the simulator is correct | `tests/run_host_tests.sh` on Linux and macOS |
| 2. BPF on FreeBSD | the `/dev/bpf` transport works on a real BSD stack (io-sock is ported from FreeBSD) through a QEMU `-netdev dgram` NIC | FreeBSD 14.4 VM, procedure below |
| 3. QNX 8.0 target | the cross-compiled binaries run on QNX 8.0 over io-sock BPF | QSTI in QEMU/KVM, `qemu/run_demo.sh` |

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

Setup (2026-12-01): QNX SDP 8.0 (`com.qnx.qnx800` 8.0.0.00141, qcc 12.2.0) on
Ubuntu 20.04 in WSL2; QNX 8.0 Quick Start Target Image
(`com.qnx.qnx800.quickstart.qemu` 0.5.0) in QEMU 4.2.1 with KVM, 4 vCPU, 4 GB, on
a Ryzen 5 5600 Windows PC. The second NIC `vtnet1` is wired to `sim/ecatsim.py`
(`-netdev socket,udp=`, the QEMU < 7.2 equivalent of `-netdev dgram`).

Reproduce with one command (boots the image, logs in on the serial console,
runs [`qemu/demo_session.txt`](../qemu/demo_session.txt), collects the traces):

```bash
scripts/build_qnx.sh x86_64
qemu/run_demo.sh ~/qnx800/images/qemu/qemu
```

**Build.** `scripts/build_qnx.sh x86_64 aarch64le` builds libsoem, the SOEM tools
and `ecat_rt_demo` for both QNX 8.0 architectures with `-Werror`. The first real
qcc build found one bug: QNX 8.0 has a separate `libm`, so `ecat_rt_demo` failed
to link (`cexp`, `sqrt`, `ceil`). Fixed in `apps/ecat_rt_demo/CMakeLists.txt`.

**Bring-up** ([full session](results/qnx800_qemu_session.txt)):

```
QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64
ecx_init on vtnet1 succeeded.
3 slaves found and configured.
Calculated workcounter 9
```

SII names, PDO mappings and FMMU setup are decoded exactly as on FreeBSD,
through io-sock's `/dev/bpf`.

**Real-time loop: the QNX tick matters.** On this image `clock_getres()` and
`ClockPeriod()` report a 1 ms system tick, and `ClockPeriod()` cannot change it
("Not supported"). Timers expire on ticks. A `clock_nanosleep(TIMER_ABSTIME)`
deadline therefore wakes the loop at whatever phase the tick happens to have
relative to the deadline. When wake-up latency plus the frame round-trip time
exceeds the 1 ms cycle, every cycle overruns and the loop runs at 500 Hz. Whether
that happens depends on luck. `ecat_rt_demo -T pulse` (the default on QNX)
instead uses a periodic timer that delivers a **pulse** to a private channel
(`timer_create` + `SIGEV_PULSE_INIT` + `MsgReceivePulse`). It stays locked to
the tick.

Same binary, same image, two separate boots (runs 4 and 5), 10 s at 1 kHz each.
Cycle jitter = |time between two consecutive wake-ups − 1000 µs|:

| Wake-up method | Run | Overruns / 10000 | Cycle jitter avg | p99 | p99.9 | WKC errors | I/O mismatches |
|---|---|---|---|---|---|---|---|
| `clock_nanosleep` | 4 | **9995** (loop ran at ~500 Hz) | 999.8 µs | 1169 µs | 1281 µs | 0 | 0 / 9999 |
| `clock_nanosleep` | 5 | 114 | 43.8 µs | 518 µs | 1048 µs | 0 | 0 / 9999 |
| timer pulse | 4 | 41 | 40.5 µs | 202 µs | 697 µs | 0 | 0 / 9999 |
| timer pulse | 5 | **17** | 38.4 µs | 170 µs | 667 µs | 0 | 0 / 9999 |

60 s runs with the pulse timer (60000 cycles):

| Run | Overruns | Cycle jitter avg | p99 | p99.9 | max | Frame round-trip avg / p99 | WKC errors | I/O mismatches |
|---|---|---|---|---|---|---|---|---|
| 4 | 71 (0.12 %) | 35.2 µs | 178 µs | 600 µs | 14.3 ms | 388.6 / 649 µs | 1 | 0 / 59997 |
| 5 | 84 (0.14 %) | 36.1 µs | 177 µs | 668 µs | 16.0 ms | 385.4 / 618 µs | 0 | 0 / 59999 |

Plots: [pulse 10 s](results/qnx800_pulse_10s.svg), [pulse 60 s](results/qnx800_pulse_60s.svg),
[clock_nanosleep 10 s, run 5](results/qnx800_sleep_10s.svg),
[clock_nanosleep 10 s, run 4](results/qnx800_sleep_10s_run4.svg) (10000 cycles took 20 s).
Traces: `results/qnx800_*.csv` (`jitter_ns` column).

**What these numbers are, and are not.** QNX runs here as a KVM guest inside
WSL2, which is itself a Hyper-V VM on a Windows desktop that was busy with other
work (a GPU training job). The millisecond spikes (max 11 to 17 ms, about 0.1 %
of cycles) are host preemptions of the whole VM. QNX cannot see or prevent
them. They do not measure QNX. What the runs do show:

- the port works end to end on QNX OS 8.0: BPF transport, slave bring-up to
  OP, 1 kHz process-data exchange with the expected working counter;
- in the six runs above (159,992 checked cycles), every frame that came back
  carried the correct I/O data. The single late frame was caught by the working
  counter, not silently accepted;
- on QNX the wake-up method matters more than the jitter numbers: the
  tick-locked pulse timer gives a reliable 1 kHz loop, while the POSIX absolute
  sleep can quietly halve the rate.

Bare-metal QNX on a Raspberry Pi 4/5 (the `aarch64le` build) is the natural
next measurement.
