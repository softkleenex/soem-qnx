# soem-qnx: an EtherCAT master for QNX OS 8.0

[![host-tests](https://github.com/softkleenex/soem-qnx/actions/workflows/host-tests.yml/badge.svg)](https://github.com/softkleenex/soem-qnx/actions/workflows/host-tests.yml)

**soem-qnx** ports [SOEM](https://github.com/OpenEtherCATsociety/SOEM), the
widely used open-source EtherCAT master, to **QNX OS 8.0**. It also includes
a **virtual EtherCAT segment**, so you can develop and demo EtherCAT
applications on QNX in QEMU without any fieldbus hardware.

**Demo video (1:49):** https://youtu.be/Ef-adeh4Nmk

EtherCAT is the dominant real-time fieldbus for robots, CNC machines,
semiconductor equipment and medical motion systems. A deterministic RTOS like
QNX is exactly where an EtherCAT master belongs, but SOEM had no QNX port. A
2021 request for one ([SOEM#576](https://github.com/OpenEtherCATsociety/SOEM/issues/576))
was closed because QNX was not freely available. With QNX Everywhere it now is.

| | |
|---|---|
| Upstream | https://github.com/OpenEtherCATsociety/SOEM @ `49fc349` (v2.0.1+, see [`UPSTREAM`](UPSTREAM)) |
| Target | QNX OS 8.0 (SDP 8.0, io-sock): `x86_64` (QEMU / PC), `aarch64le` (Raspberry Pi 4/5) |
| Toolchain | QNX SDP 8.0 `qcc` (`gcc_ntox86_64`, `gcc_ntoaarch64le`) + CMake ≥ 3.28 |
| License | GPL-3.0 (same as SOEM) |

## What's in the box

```
port/oshw/qnx/nicdrv.c     new NIC driver: raw EtherCAT frames through io-sock's /dev/bpf
port/osal/qnx/osal.c       OS layer: SCHED_FIFO threads, priority-inheritance mutexes
port/cmake/QNX.cmake       SOEM platform file for QNX (links libsocket, io-sock headers)
patches/0001-*.patch       3-line upstreamable CMake change (SOEM_PLATFORM selector)
cmake/qnx.nto.toolchain.cmake   CMake toolchain for qcc (qnx-ports conventions)
qnx-ports/SOEM/            build files in qnx-ports/build-files layout, ready to contribute
apps/ecat_rt_demo/         1 kHz real-time control loop: 2-axis motion + I/O loopback + jitter report
sim/ecatsim.py             virtual EtherCAT segment (ESC registers, SII EEPROM, AL state
                           machine, FMMUs, all datagram types), over QEMU's -netdev dgram
qemu/run_qnx_ecat.sh       boots the QNX 8.0 QSTI image with a 2nd NIC wired to ecatsim
qemu/run_demo.sh           one command: boot QNX, run the demo on the serial console, collect traces
tests/run_host_tests.sh    end-to-end regression tests (real SOEM tools vs. the simulator)
docs/CODELAB.md            tutorial: porting a raw-Ethernet Linux library to QNX 8.0 with BPF
```

The repository contains only the porting work. Upstream SOEM is fetched at a
pinned commit by `scripts/fetch_upstream.sh`. We do not copy its history.

## How the port works

```
 ecat_rt_demo / slaveinfo / your app            (unchanged SOEM API)
 ─────────────────────────────────────────
 SOEM core: ec_main, ec_config, ec_coe ...      (unchanged upstream code)
 ─────────────────────────────────────────
 osal/qnx   clock_nanosleep(TIMER_ABSTIME), SCHED_FIFO, PTHREAD_PRIO_INHERIT
            (ecat_rt_demo's cycle: periodic timer → pulse → MsgReceivePulse)
 oshw/qnx   nicdrv.c ── transport "vtnet1"  → /dev/bpf  (io-sock, raw Ethernet)
                     └─ transport "udp:ip:port" → UDP tunnel (simulator / CI)
 ─────────────────────────────────────────
 QNX OS 8.0 microkernel + io-sock   ── NIC ──  EtherCAT slaves (real or ecatsim)
```

Linux SOEM sends frames through an `AF_PACKET` raw socket. **QNX has no
`AF_PACKET`.** QNX 8.0's io-sock networking stack is derived from FreeBSD and
exposes link-layer access through the Berkeley Packet Filter device. The new
driver (`port/oshw/qnx/nicdrv.c`):

- opens `/dev/bpf` and binds it to the NIC (`BIOCSETIF`), enables promiscuous
  mode (`BIOCPROMISC`) and immediate delivery (`BIOCIMMEDIATE`);
- installs a 4-instruction BPF program so io-sock only hands EtherType
  `0x88A4` frames to the master (`BIOCSETF`);
- captures inbound frames only (`BIOCSDIRECTION`/`BPF_D_IN`), so the master never
  mistakes its own transmitted frame for the one coming back from the ring;
- sends complete Ethernet frames with SOEM's source MAC (`BIOCSHDRCMPLT`), which
  SOEM's cable-redundancy logic needs to tell primary and secondary frames apart;
- unpacks the `bpf_hdr`-framed capture buffer, which can hold several frames per
  `read()`, into SOEM's one-frame-at-a-time receive path, and waits with
  `select()` instead of spinning.

The frame bookkeeping (index buffers, out-of-order handling, redundancy) is
upstream code and left unchanged.

The second transport, `udp:<ip>:<port>`, puts each Ethernet frame in one UDP
datagram. That is the same framing QEMU uses for `-netdev dgram`. It lets the
unmodified master talk to the simulator directly, which the regression tests
use on Linux and macOS.

## The virtual EtherCAT segment

`sim/ecatsim.py` (Python standard library only) simulates a line of EtherCAT
slaves with enough fidelity for an unmodified master to bring them all the way
to OP:

- every datagram type (APRD/APWR/APRW, FPRD/FPWR/FPRW, BRD/BWR/BRW, LRD/LWR/LRW,
  ARMW/FRMW) with correct working-counter and auto-increment rules;
- the SII EEPROM interface, backed by generated SII images (identity, strings,
  General/SM/FMMU/TxPDO/RxPDO categories, checksum);
- the AL state machine with error flag, AL status codes and SyncManager checks on
  PRE-OP → SAFE-OP (a misconfigured master is refused like real hardware would);
- bit-granular FMMU mapping, DL status/topology bits, and fault injection (`--loss`).

Device models: `io` (8 DO wired back to 8 DI plus a cycle counter) and `axis`
(a velocity-controlled servo drive with first-order dynamics).

Wire it to a QEMU guest with `-netdev dgram` and the guest's NIC sees an
EtherCAT segment. No root, TAP device or bridge is needed on the host.

## Quick start

### 1. Host-only (no QNX needed): tests and simulator

```bash
scripts/build_host.sh          # builds SOEM + this port for Linux/macOS (udp transport)
tests/run_host_tests.sh        # 16 sim unit tests + slaveinfo + simple_ng + ecat_rt_demo + fault injection
```

### 2. Build for QNX OS 8.0

Requires QNX SDP 8.0 (free non-commercial license via
[QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere))
on a Linux host, or in the [qnx-ports Docker image](https://github.com/qnx-ports/build-files/tree/main/docker).

```bash
source ~/qnx800/qnxsdp-env.sh
scripts/build_qnx.sh x86_64            # or: aarch64le, or both (default)
ls build/qnx-x86_64/install/bin        # slaveinfo simple_ng ecat_rt_demo eepromtool ...
```

Alternatively use the qnx-ports layout: `make -C qnx-ports/SOEM install`.

### 3. Run on QNX 8.0 in QEMU against the virtual segment

Install the QNX 8.0 Quick Start Target Image (`com.qnx.qnx800.quickstart.qemu`)
with QNX Software Center and unpack it (`~/qnx800/images/qemu/unpack_qemu_image.sh`).
Then, on a Linux host with QEMU (KVM recommended):

```bash
qemu/run_demo.sh ~/qnx800/images/qemu/qemu
```

This starts the simulator (1 I/O module + 2 servo axes) and a small file
server, boots QNX with `vtnet1` wired to the simulator, logs in on the serial
console (root/root), fetches the binaries with `curl`, and runs the session in
[`qemu/demo_session.txt`](qemu/demo_session.txt): `slaveinfo vtnet1 -map`, then
`ecat_rt_demo` in both wake-up modes. Traces land in `build/qemu-run/serve/upload/`.

To drive it by hand instead: `python3 sim/ecatsim.py --listen 127.0.0.1:6001
--slaves io,axis,axis` in one terminal, `qemu/run_qnx_ecat.sh <QSTI_DIR>` in
another, and run `slaveinfo vtnet1 -map` / `ecat_rt_demo vtnet1` on the QNX
console.

On real hardware, connect the slaves to a spare NIC and pass its name
(`ifconfig -a`) instead of `vtnet1`.

## ecat_rt_demo

A complete real-time application, not just a bring-up test. Each 1 ms cycle it
wakes in a `SCHED_FIFO` thread, runs a position
controller for two servo axes (they trace a circle), drives a running-light
pattern on the digital outputs and checks that the looped-back inputs match
the previous cycle, then exchanges everything in a single LRW frame. It
finishes with a report:

Measured on QNX OS 8.0 (QSTI in QEMU/KVM, 60 s at 1 kHz,
[full session](docs/results/qnx800_qemu_session.txt)):

```
control loop running: 1000 us cycle, SCHED_FIFO priority 60, 60 s, woken by a periodic timer pulse
=== ecat_rt_demo report: 60000 cycles of 1000 us on vtnet1 ===
cycle jitter     min    0.0  avg   36.1  p99    177  p99.9    668  max 16009.1 us  (|period - 1000 us|)
frame round-trip min  252.1  avg  385.4  p99    618  p99.9   1221  max  3755.4 us
overruns 84   WKC errors 0 (expected WKC 9)
longest gap      17009.1 us between two cycles
I/O loopback     59999 checked, 0 mismatches
axis tracking    rms 1120  max 45164 counts (amplitude 200000)
```

The rare multi-millisecond gaps are host stalls of the whole VM: QNX runs as a
KVM guest inside WSL2 on a busy Windows desktop. See [docs/TESTING.md](docs/TESTING.md#3-qnx-os-80-qsti-qemu-x86_64).

**Waking up on QNX: timer pulses.** QNX timers expire on the system tick (1 ms
on the QSTI, and `ClockPeriod()` reports it cannot be changed). A POSIX
`clock_nanosleep(TIMER_ABSTIME)` loop wakes at a random tick phase. In one boot
it missed 9995 of 10000 cycles (it ran at 500 Hz). In the next it missed 114.
So by default on QNX the loop is driven by a periodic timer that sends a
**pulse** to a private channel (`timer_create` + `SIGEV_PULSE_INIT` +
`MsgReceivePulse`). That loop stays locked to the tick and missed 41 and 17 cycles
in the same two boots. `-T sleep` selects the POSIX path for comparison.

Other QNX options: `-C <cpu>` pins the control thread with
`ThreadCtl(_NTO_TCTL_RUNMASK)`, `-t <ns>` tries `ClockPeriod()`, and memory is
locked with `mlockall()`. `-o trace.csv` logs every cycle, which you can plot
with `python3 tools/plot_trace.py trace.csv`.

## Evidence of QNX use

| What | Where |
|---|---|
| io-sock BPF raw-Ethernet transport (no AF_PACKET on QNX) | `port/oshw/qnx/nicdrv.c`: `ecx_open_bpf()`, `ecx_raw_recv()` |
| QNX real-time threading (explicit SCHED_FIFO, PI mutexes) | `port/osal/qnx/osal.c`: `osal_thread_create_rt()` |
| QNX build integration (`libsocket`, `_QNX_SOURCE`, io-sock headers) | `port/cmake/QNX.cmake` |
| qcc cross toolchain, both QNX 8.0 architectures | `cmake/qnx.nto.toolchain.cmake`, `scripts/build_qnx.sh` |
| qnx-ports build-files integration | `qnx-ports/SOEM/` |
| Periodic timer → pulse → `MsgReceivePulse` drives the RT loop | `apps/ecat_rt_demo/ecat_rt_demo.c`: `rt_thread()` |
| `ThreadCtl(_NTO_TCTL_RUNMASK)`, `ClockPeriod()`, `mlockall()` | `apps/ecat_rt_demo/ecat_rt_demo.c` |
| QNX 8.0 QSTI in QEMU with a dedicated EtherCAT NIC, scripted serial session | `qemu/run_qnx_ecat.sh`, `qemu/serial_session.py`, `qemu/run_demo.sh` |
| Output captured on QNX 8.0 | `docs/results/qnx800_qemu_session.txt`, `docs/results/qnx800_*.svg` |

## Test status

| Environment | What ran | Result |
|---|---|---|
| macOS 27 (arm64, clang) | full `tests/run_host_tests.sh`, `-Werror` | pass |
| Ubuntu 24.04 (gcc 13) | full `tests/run_host_tests.sh`, `-Werror` | pass |
| FreeBSD 14.4 VM (`bpf(4)`, the stack io-sock derives from) | `slaveinfo` + `ecat_rt_demo` over `/dev/bpf` on a QEMU `-netdev dgram` NIC | pass: 3 slaves to OP, 10000 cycles, 0 I/O mismatches ([details](docs/TESTING.md)) |
| QNX OS 8.0 QSTI (QEMU/KVM x86_64) | qcc build (x86_64 + aarch64le, `-Werror`), `slaveinfo` + `ecat_rt_demo` over io-sock `/dev/bpf` on `vtnet1` | pass: 3 slaves to OP, 60000 cycles at 1 kHz, cycle jitter avg 36 µs / p99 177 µs, 0 I/O mismatches ([details](docs/TESTING.md#3-qnx-os-80-qsti-qemu-x86_64)) |

## Upstreaming

- `patches/0001` is a small, independent CMake change that is suitable for upstream SOEM.
- `qnx-ports/SOEM/` is ready to propose to `qnx-ports/build-files`.
- `osal/qnx` + `oshw/qnx` follow SOEM's layout for platform ports (like `contrib/oshw/*`).

## License

GPL-3.0-only, same as SOEM (SOEM is dual-licensed GPLv3/commercial; this port
uses the GPLv3 terms). Files derived from SOEM keep their upstream notices.
`sim/`, `apps/`, `tests/` and the scripts are original work under the same license.
