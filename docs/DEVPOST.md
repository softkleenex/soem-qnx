# Devpost submission text (draft)

**Project name:** soem-qnx: an EtherCAT master for QNX 8.0, with a virtual EtherCAT segment

**Category:** Open-Source Contribution & Ports

**Upstream project:** https://github.com/OpenEtherCATsociety/SOEM

**Repository:** https://github.com/softkleenex/soem-qnx

**Codelab (Best Codelab / Tutorial):** https://github.com/softkleenex/soem-qnx/blob/main/docs/CODELAB.md

**Tagline:** Robots, CNC machines and medical motion systems talk EtherCAT. Now QNX 8.0 can be their master.

---

## Inspiration

EtherCAT is the most widely used real-time Ethernet fieldbus. It connects the
servo drives in robot arms, CNC machines, wafer handlers and medical motion
systems. The controller that drives the bus, the *EtherCAT master*, has to send
a frame every 1 ms (or faster) and must never be late. That is a hard
real-time job, and QNX is built for it.

The most popular open-source EtherCAT master is SOEM (2,100+ stars). It runs
on Linux, Windows, RTEMS, VxWorks and others, but not on QNX. In 2021 someone
asked for a QNX port (SOEM issue #576). The answer was, in short, that QNX is
not free software. With QNX Everywhere it now is, so we ported it.

## What it does

- **Ports SOEM to QNX OS 8.0** (x86_64 and aarch64le). Applications use the
  unchanged SOEM API.
- **Adds a new raw-Ethernet driver for io-sock.** QNX has no Linux
  `AF_PACKET`, so the port sends and receives EtherCAT frames through io-sock's
  Berkeley Packet Filter device (`/dev/bpf`). It filters EtherType 0x88A4 in
  the stack, reads inbound frames only, unpacks multi-frame BPF reads, and keeps
  the source MAC that SOEM's cable redundancy depends on.
- **Ships a real-time demo application** (`ecat_rt_demo`). It runs a 1 kHz
  SCHED_FIFO control loop that drives two servo axes along a circle and runs a
  digital-I/O loopback check, then reports wake-up latency and frame round-trip
  percentiles (p99, p99.9, max). It uses QNX-specific `ClockPeriod()` and
  `ThreadCtl(_NTO_TCTL_RUNMASK)`.
- **Includes a virtual EtherCAT segment** (`ecatsim.py`), so anyone can try
  EtherCAT on QNX in QEMU without hardware. It simulates EtherCAT slave
  controllers closely enough for an unmodified master to take them to OP: all
  datagram types and working-counter rules, SII EEPROM, AL state machine with
  error codes, bit-level FMMUs, and servo-axis and I/O device models. It
  connects to QEMU's `-netdev dgram`, so the QNX guest sees a real EtherCAT
  link on its second NIC. No root, TAP or bridge is needed on the host.
- **Is ready to upstream:** a 3-line CMake patch for SOEM and build files in
  the qnx-ports/build-files layout.

## How we built it

1. We read the SOEM sources and found the Linux-specific code. All of it is in
   the NIC driver (`AF_PACKET` socket) and the OS layer.
2. We mapped each `AF_PACKET` operation to io-sock BPF ioctls (`BIOCSETIF`,
   `BIOCPROMISC`, `BIOCIMMEDIATE`, `BIOCSHDRCMPLT`, `BIOCSDIRECTION`, `BIOCSETF`).
   We added a receive queue because a BPF `read()` can return several frames
   while SOEM consumes one at a time.
3. We wrote the OS layer for QNX: real-time threads created with explicit
   `SCHED_FIFO` attributes, and priority-inheritance mutexes.
4. We built the virtual segment from the EtherCAT register and SII
   specifications and tested it with 16 unit tests.
5. We added a second transport, `udp:<ip>:<port>`, which uses the same framing
   as QEMU dgram. CI uses it to run the real SOEM tools (`slaveinfo`,
   `simple_ng`, `ecat_rt_demo`) against the simulator on Linux and macOS on
   every push.
6. We tested the BPF path on FreeBSD 14.4, the stack io-sock is ported from,
   in a VM wired to the simulator. Then we ran it on QNX 8.0 in QEMU.

## Challenges we ran into

- **No `AF_PACKET` on QNX.** We had to redesign the receive path around BPF's
  buffered, multi-frame semantics without touching SOEM's frame-index and
  redundancy logic.
- **Capturing our own frames.** Without `BIOCSDIRECTION`, the master reads
  back the frame it just sent and takes it for the reply from the ring. The
  working counter then looks valid even though no slave saw the frame.
- **Testing a fieldbus stack without a fieldbus.** We wrote a slave simulator
  realistic enough that SOEM's configuration code accepts it, including
  refusing SAFE-OP when the SyncManagers are misconfigured.

## Accomplishments that we're proud of

- An unmodified upstream master configures and runs three simulated slaves at
  1 kHz with zero working-counter errors and zero I/O loopback mismatches.
- With 2% injected frame loss, every lost frame is detected and reported, not hidden.
- The QNX port builds with `-Werror` on QNX, Linux, macOS and FreeBSD, and is
  tested end to end on three of them in CI or a VM.

## What we learned

- io-sock's FreeBSD heritage makes BPF a capable raw-Ethernet API, and the QNX
  docs point you to FreeBSD's man pages for the details.
- QEMU's dgram backend is an easy way to give a QNX guest a private
  "physical" Ethernet link to a host process.

## What's next

- Distributed-clock (DC) simulation, and CoE mailbox support in the simulator,
  so CiA 402 drives can be emulated.
- A QNX resource manager that exposes the process image as `/dev/ecat/...`,
  so non-real-time processes can read and write I/O through the filesystem.
- Upstream the CMake patch to SOEM and propose `ports/SOEM` to qnx-ports.

## Evidence of QNX use (for reviewers)

| What | File / function |
|---|---|
| io-sock BPF transport | `port/oshw/qnx/nicdrv.c`: `ecx_open_bpf()`, `ecx_raw_recv()`, `ecx_wait_readable()` |
| QNX real-time OS layer | `port/osal/qnx/osal.c`: `osal_thread_create_rt()`, `osal_mutex_create()` |
| QNX build integration | `port/cmake/QNX.cmake`, `cmake/qnx.nto.toolchain.cmake`, `qnx-ports/SOEM/` |
| QNX APIs in the demo | `apps/ecat_rt_demo/ecat_rt_demo.c`: `ClockPeriod()`, `ThreadCtl(_NTO_TCTL_RUNMASK)`, `mlockall()` |
| QNX 8.0 target run | `qemu/run_qnx_ecat.sh`, `qemu/target_demo.sh`, results in `docs/TESTING.md` |

## Built with

QNX SDP 8.0 · io-sock · C · CMake · qcc · QEMU · Python · SOEM

## Build and run instructions (summary)

- **QNX version:** QNX OS 8.0 (SDP 8.0, QNX Everywhere)
- **Target:** QEMU x86_64 (QNX 8.0 Quick Start Target Image); aarch64le also builds
- **Toolchain:** qcc (`gcc_ntox86_64` / `gcc_ntoaarch64le`) + CMake ≥ 3.28

```bash
source ~/qnx800/qnxsdp-env.sh && scripts/build_qnx.sh x86_64
python3 sim/ecatsim.py --listen 127.0.0.1:6001 --slaves io,axis,axis
qemu/run_qnx_ecat.sh ~/qnx800/images/qemu/qemu
scp -P 2222 build/qnx-x86_64/install/bin/{slaveinfo,ecat_rt_demo} qemu/target_demo.sh root@localhost:/tmp/
ssh -p 2222 root@localhost /tmp/target_demo.sh vtnet1 10
```
