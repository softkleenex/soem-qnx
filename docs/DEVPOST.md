# Devpost submission text (draft)

**Project name:** soem-qnx: an EtherCAT master for QNX 8.0, with a virtual EtherCAT segment

**Category:** Open-Source Contribution & Ports

**Upstream project:** https://github.com/OpenEtherCATsociety/SOEM

**Repository:** https://github.com/softkleenex/soem-qnx

**Codelab (Best Codelab / Tutorial):** https://github.com/softkleenex/soem-qnx/blob/main/docs/CODELAB.md

**Demo video:** https://youtu.be/Ef-adeh4Nmk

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
  SCHED_FIFO control loop that drives two servo axes along a circle and checks
  a digital-I/O loopback every cycle, then reports cycle jitter and frame
  round-trip percentiles (p99, p99.9, max). On QNX the loop is woken by a
  periodic timer that delivers a **pulse** to a private channel
  (`timer_create` + `SIGEV_PULSE_INIT` + `MsgReceivePulse`), which stays locked
  to the system tick. It can also pin itself to a CPU with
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
   in a VM wired to the simulator.
7. We ran it on QNX OS 8.0: the Quick Start Target Image in QEMU/KVM, with
   `vtnet1` wired to the simulator. A small script logs in on the serial
   console and runs the whole session (`qemu/run_demo.sh`). The first runs
   showed that the loop's wake-up method decides whether it really runs at
   1 kHz (see Challenges), so we added the pulse-timer mode and measured both.

## Challenges we ran into

- **No `AF_PACKET` on QNX.** We had to redesign the receive path around BPF's
  buffered, multi-frame semantics without touching SOEM's frame-index and
  redundancy logic.
- **Capturing our own frames.** Without `BIOCSDIRECTION`, the master reads
  back the frame it just sent and takes it for the reply from the ring. The
  working counter then looks valid even though no slave saw the frame.
- **The 1 ms tick.** On the QNX 8.0 image the system tick is 1 ms and
  `ClockPeriod()` cannot change it ("Not supported"). Timers expire on ticks, so a
  POSIX `clock_nanosleep(TIMER_ABSTIME)` loop wakes at whatever phase the tick
  has relative to its deadline. In one boot the loop missed **9995 of 10000**
  cycles (it quietly ran at 500 Hz). In the next boot it missed 114. A QNX
  periodic timer that sends a pulse is tick-locked and missed 41 and 17 cycles
  in the same two boots. On QNX, the QNX-native primitive is the reliable choice
  here, and the demo now uses it by default.
- **Measuring honestly.** Our first jitter numbers drifted because we compared
  wake-ups against an ideal 1.000 ms grid, but the tick-driven timer period is
  slightly different. We switched to cycle-period jitter (time between two
  consecutive wake-ups minus 1 ms), which treats both wake-up methods the same.
  QNX does not queue a timer pulse twice, so merged expiries after a host stall
  are counted as overruns.
- **Testing a fieldbus stack without a fieldbus.** We wrote a slave simulator
  realistic enough that SOEM's configuration code accepts it, including
  refusing SAFE-OP when the SyncManagers are misconfigured.

## Accomplishments that we're proud of

- On QNX OS 8.0 (QEMU/KVM), an unmodified upstream master brings three
  simulated slaves to OP through io-sock BPF and runs them at 1 kHz. Over
  60,000 cycles with the pulse timer: average cycle jitter 36 µs, p99 177 µs,
  0 I/O loopback mismatches, 0 working-counter errors. In all six QNX runs
  (159,992 checked cycles), no frame carried wrong I/O data.
- The same holds on the host and in CI: zero working-counter errors and zero
  I/O mismatches against the simulator.
- With 2% injected frame loss, every lost frame is detected and reported, not hidden.
- The QNX port builds with `-Werror` on QNX, Linux, macOS and FreeBSD, and is
  tested end to end on three of them in CI or a VM.

## What we learned

- io-sock's FreeBSD heritage makes BPF a capable raw-Ethernet API, and the QNX
  docs point you to FreeBSD's man pages for the details.
- QEMU's dgram (or `socket,udp=`) backend is an easy way to give a QNX guest a
  private "physical" Ethernet link to a host process.
- On a tick-based kernel, how a periodic loop waits matters as much as its
  priority. QNX's timer pulses are the natural fit for a cyclic fieldbus master.
- Numbers from a VM inside a VM on a busy desktop include host stalls (rare
  10 to 17 ms gaps). We report them, label them, and leave bare-metal
  measurements on a Raspberry Pi as the next step.

## What's next

- Run the aarch64le build on a Raspberry Pi 4/5 with real EtherCAT slaves
  and publish bare-metal jitter numbers.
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
| QNX timer pulses / message passing in the RT loop | `apps/ecat_rt_demo/ecat_rt_demo.c`: `rt_thread()` (`ChannelCreate`, `ConnectAttach`, `SIGEV_PULSE_INIT`, `timer_create`, `MsgReceivePulse`) |
| Other QNX APIs in the demo | `ThreadCtl(_NTO_TCTL_RUNMASK)`, `ClockPeriod()` (reports "Not supported" on the image), `mlockall()` |
| QNX 8.0 target run | `qemu/run_qnx_ecat.sh`, `qemu/serial_session.py`, `qemu/run_demo.sh`; output in `docs/results/qnx800_qemu_session.txt`, numbers in `docs/TESTING.md` §3 |

## Built with

QNX SDP 8.0 · io-sock · C · CMake · qcc · QEMU · Python · SOEM

## Build and run instructions (summary)

- **QNX version:** QNX OS 8.0 (SDP 8.0, QNX Everywhere)
- **Target:** QEMU x86_64 with KVM (QNX 8.0 Quick Start Target Image 0.5.0); aarch64le also builds
- **Toolchain:** qcc (`gcc_ntox86_64` / `gcc_ntoaarch64le`) + CMake ≥ 3.28

```bash
source ~/qnx800/qnxsdp-env.sh && scripts/build_qnx.sh x86_64
cd ~/qnx800/images/qemu && ./unpack_qemu_image.sh && cd -
qemu/run_demo.sh ~/qnx800/images/qemu/qemu   # boots QNX, runs slaveinfo + ecat_rt_demo on vtnet1
```
