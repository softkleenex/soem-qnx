# Demo video script (target 2:45, hard limit < 3:00)

Format: screen recording with on-screen captions. Narration is optional; the
same lines can be read by a TTS voice or shown as captions only. No music, no
third-party logos. Mask any personal names in terminal prompts or window titles.

Layout for the live part: three terminals side by side.
- **Left:** `ecatsim` (the virtual EtherCAT segment), host
- **Center:** QNX 8.0 serial/SSH console in QEMU
- **Right:** source code / plot

| Time | Screen | Caption / narration |
|---|---|---|
| 0:00–0:12 | Title card: "soem-qnx: an EtherCAT master for QNX 8.0" + repo URL | "Robot arms, CNC machines and medical motion systems run on EtherCAT. Their controller must send a frame every millisecond and never be late, which is a job for QNX." |
| 0:12–0:25 | GitHub issue SOEM#576 (2021): "QNX platform support?" → reply "QNX is not exactly free software" | "SOEM is the most popular open-source EtherCAT master. It had no QNX port, because QNX wasn't free. With QNX Everywhere it is, so we ported it." |
| 0:25–0:50 | `port/oshw/qnx/nicdrv.c`: scroll `ecx_open_bpf()` (ioctl list, the 4-line BPF filter), then the `bpf_hdr` loop in `ecx_raw_recv()` | "QNX has no Linux AF_PACKET. The new driver uses io-sock's Berkeley Packet Filter: bind to the NIC, filter EtherCAT's EtherType inside the stack, read inbound frames only, and unpack several frames per read." |
| 0:50–1:05 | Diagram (README "How the port works") → `sim/ecatsim.py` header | "No EtherCAT hardware? We built a virtual segment: simulated slave controllers with registers, EEPROM, state machine and FMMUs, wired to QEMU's second NIC." |
| 1:05–1:20 | Left: `python3 sim/ecatsim.py --slaves io,axis,axis` starts. Center: QNX QEMU boots, `uname -a` shows QNX 8.0, `ifconfig -a` shows vtnet1 | "Here's QNX 8.0 in QEMU. vtnet1 is the EtherCAT cable." |
| 1:20–1:45 | Center: `slaveinfo vtnet1 -map` → "3 slaves found", names, PDO mapping. Left: status lines switch INIT → PRE-OP → SAFE-OP | "The unmodified SOEM tools find three slaves, read their EEPROMs, map process data and bring them to SAFE-OP." |
| 1:45–2:15 | Center: `ecat_rt_demo vtnet1 -d 10` live lines (wkc=9/9, X/Y positions). Left: OP, axes enabled, positions changing, I/O pattern rotating | "Now a 1 kHz SCHED_FIFO control loop. Two servo axes trace a circle, and a digital I/O pattern is looped back and checked every cycle." |
| 2:15–2:35 | Center: final report (latency p99.9/max, WKC errors 0, 0 loopback mismatches). Right: `plot_trace.py` SVG (circle + latency histogram) | "Ten thousand cycles: zero working-counter errors, zero I/O mismatches, with wake-up latency percentiles measured on QNX." |
| 2:35–2:45 | Right: `tests/run_host_tests.sh` "ALL HOST TESTS PASSED" + CI badge, `docs/CODELAB.md` title | "CI tests the whole stack on every push, and a codelab shows how to port any raw-Ethernet library to QNX 8.0. github.com/softkleenex/soem-qnx" |

## Recording checklist

- [ ] Terminal font ≥ 18 pt, 1920×1080, dark theme
- [ ] Prompt shows `root@qnx` / neutral host name, not a personal name (`export PS1='$ '`)
- [ ] Start `ecatsim` with `--status 0.5` for lively status lines
- [ ] Record the QNX run once uncut (it is the "functioning on the device" proof), then edit
- [ ] Captions burned in (also helps the judges who watch muted)
- [ ] Export < 3:00, upload to YouTube as **Public**, put the link in Devpost
