# Demo video (1:48)

Motion-graphics video rendered with Remotion. One sentence per screen, large text.
All terminal lines and the X/Y circle come from a real QNX OS 8.0 session
(QSTI in QEMU/KVM, `qemu/run_demo.sh`, see [results](results/qnx800_qemu_session.txt)).
The music is original, synthesized for the video. No narration, no third-party
audio or logos.

| Time | Screen | On-screen text |
|---|---|---|
| 0:00 | EtherCAT line: master + 2 drives + I/O, a frame travelling | "Robots and CNC machines run on EtherCAT." / "A frame every 1 ms. Never late." |
| 0:08 | SOEM issue #576 card (2021) | "The top open-source EtherCAT master had no QNX port." |
| 0:16 | Title | "QNX is free now. So we ported it." |
| 0:20 | Software stack, new BPF driver layer highlighted | "QNX has no AF_PACKET." / "So we wrote a raw-Ethernet driver for io-sock." |
| 0:32 | QNX in QEMU ↔ ecatsim diagram | "No EtherCAT hardware? We simulate the bus." |
| 0:40 | Real console: `uname -a`, `slaveinfo vtnet1 -map` | "Unmodified SOEM finds all three slaves." |
| 0:56 | X/Y circle drawn from the real 10 s trace, cycle counter | "A 1 kHz control loop. Two axes draw a circle." |
| 1:08 | 9995 / 10000 card, then tick diagram | "But in one boot, the POSIX sleep loop:" / "QNX timers fire on a 1 ms tick." |
| 1:20 | Timer pulse code, then 9995 · 114 vs 41 · 17 | "The fix: let QNX wake us with a timer pulse." |
| 1:32 | 36 µs / 177 µs / 0 cards | "60 seconds at 1 kHz on QNX 8.0:" |
| 1:40 | End card | repo URL, measurement note |

Numbers: [docs/TESTING.md §3](TESTING.md#3-qnx-os-80-qsti-qemu-x86_64).
