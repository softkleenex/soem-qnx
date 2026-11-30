# Codelab: Raw Ethernet on QNX 8.0, porting an `AF_PACKET` library to io-sock BPF and testing it in QEMU without hardware

**Duration:** about 60 minutes · **Level:** intermediate · **QNX version:** QNX OS 8.0 (SDP 8.0, io-sock)

Industrial and automotive protocols such as EtherCAT, PROFINET RT, AVB/TSN
talkers, or a custom sensor link put their own frames straight onto Ethernet
with no IP underneath. On Linux, almost every open-source implementation does
that with an `AF_PACKET` raw socket. When you port one of them to QNX, this is
the first wall you hit:

```
fatal error: netpacket/packet.h: No such file or directory
```

QNX does not have `AF_PACKET`. In this codelab you will learn the QNX 8.0
replacement, the **Berkeley Packet Filter (BPF)** device provided by io-sock.
You will also build a test setup in which a QNX VM exchanges raw frames with a
script on your host through a virtual cable, with no TAP device, bridge, root
on the host, or extra hardware.

You will:

1. Find the Linux-only code in a raw-socket library.
2. Replace it with `/dev/bpf`: open, bind, filter, read and write.
3. Handle the one BPF behaviour that trips up every first port: several frames per `read()`.
4. Cross-compile with `qcc` and CMake.
5. Give a QNX QEMU guest a second NIC that is wired to a UDP socket on the host.
6. Measure raw-frame round trips with the `rawping` example.
7. Apply the same recipe to a real library ([SOEM, the EtherCAT master](https://github.com/OpenEtherCATsociety/SOEM)).

Everything here is in the [`soem-qnx`](https://github.com/softkleenex/soem-qnx)
repository: `examples/rawping/` for steps 2–6 and `port/oshw/qnx/` for step 7.

---

## 1. Prerequisites (10 min)

- QNX SDP 8.0 with a free non-commercial license from
  [QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere).
- The QNX 8.0 Quick Start Target Image for QEMU: install the
  `com.qnx.qnx800.quickstart.qemu` package in the QNX Software Center, then run
  `~/qnx800/images/qemu/unpack_qemu_image.sh`.
- QEMU 7.2 or newer on the host (`qemu-system-x86_64 --version`). The
  `-netdev dgram` backend used below was added in 7.2.
- Python 3 on the host.

```bash
source ~/qnx800/qnxsdp-env.sh
git clone https://github.com/softkleenex/soem-qnx && cd soem-qnx
```

---

## 2. Find what will not port (5 min)

Search the library for the Linux raw-socket API:

```bash
grep -rnE "AF_PACKET|PF_PACKET|sockaddr_ll|netpacket/packet.h|SIOCGIFINDEX|ETH_P_" src/
```

In SOEM, every hit is in one file, `oshw/linux/nicdrv.c`:

```c
*psock = socket(PF_PACKET, SOCK_RAW, htons(ETH_P_ECAT));     /* raw socket, one EtherType */
ioctl(*psock, SIOCGIFINDEX, &ifr);                           /* NIC name -> index */
ifr.ifr_flags |= IFF_PROMISC | IFF_BROADCAST;                /* promiscuous */
ioctl(*psock, SIOCSIFFLAGS, &ifr);
bind(*psock, (struct sockaddr *)&sll, sizeof(sll));          /* bind to NIC + EtherType */
send(sock, frame, len, 0);                                   /* one frame */
recv(sock, buf, len, MSG_DONTWAIT);                          /* one frame */
```

This pattern is a good sign. Well-structured libraries keep the raw socket
behind a small "NIC driver" layer, so the port replaces that layer and leaves
the protocol code alone.

---

## 3. The BPF equivalent of each call (15 min)

io-sock is QNX 8.0's networking stack. It is ported from FreeBSD and implements
FreeBSD's `bpf(4)` interface (QNX docs: *High-Performance Networking Stack
(io-sock) User's Guide → Packet Filtering*). Here is each Linux call next to its
BPF equivalent:

| Linux (`AF_PACKET`) | QNX 8.0 io-sock (`/dev/bpf`) |
|---|---|
| `socket(PF_PACKET, SOCK_RAW, htons(type))` | `open("/dev/bpf", O_RDWR)` |
| `bind()` to an ifindex | `ioctl(fd, BIOCSETIF, &ifr)` with the interface **name** |
| protocol argument filters the EtherType | a BPF program installed with `BIOCSETF` |
| `IFF_PROMISC` via `SIOCSIFFLAGS` | `ioctl(fd, BIOCPROMISC, NULL)` |
| frames delivered as they arrive | `BIOCIMMEDIATE` = 1 (otherwise BPF waits for its buffer to fill) |
| kernel fills in the source MAC? no | `BIOCSHDRCMPLT` = 1 so your source MAC is kept |
| `PACKET_IGNORE_OUTGOING` | `BIOCSDIRECTION` = `BPF_D_IN` |
| `recv()` returns one frame | `read()` returns **one or more** frames, each prefixed by `struct bpf_hdr` |
| `send()` | `write()` of a complete Ethernet frame |

Here it is in code, from `examples/rawping/rawping.c`:

```c
static int bpf_open(const char *ifname, u_int *buflen)
{
   /* "ether proto 0x88B5" compiled by hand: load the EtherType half-word at
    * offset 12, accept the packet if it matches, drop it otherwise */
   static struct bpf_insn filter[] = {
       BPF_STMT(BPF_LD + BPF_H + BPF_ABS, 12),
       BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, 0x88B5, 0, 1),
       BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
       BPF_STMT(BPF_RET + BPF_K, 0),
   };
   struct bpf_program prog = {sizeof(filter) / sizeof(filter[0]), filter};
   struct ifreq ifr;
   u_int one = 1;
   int fd = open("/dev/bpf", O_RDWR);           /* io-sock provides a cloning device */

   memset(&ifr, 0, sizeof(ifr));
   strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
   ioctl(fd, BIOCSETIF, &ifr);                   /* attach to the NIC, e.g. "vtnet1" */
   ioctl(fd, BIOCIMMEDIATE, &one);               /* deliver every frame immediately */
   ioctl(fd, BIOCSHDRCMPLT, &one);               /* we supply the source MAC */
   ioctl(fd, BIOCPROMISC, NULL);                 /* accept frames to our made-up MAC */
   ioctl(fd, BIOCSETF, &prog);                   /* filter in the stack, not in your app */
   ioctl(fd, BIOCGBLEN, buflen);                 /* read() MUST use this buffer size */
   u_int dir = BPF_D_IN;
   ioctl(fd, BIOCSDIRECTION, &dir);              /* don't capture what we transmit */
   return fd;
}
```

Why the filter matters on a real-time system: without it, io-sock copies
*every* frame on the NIC (ARP, IPv6 neighbour discovery, broadcast storms) into
your process, and your control loop pays for that. A 4-instruction program
runs inside io-sock and drops them before any copy.

Order matters for one call. `BIOCSBLEN`, which sets a bigger capture buffer,
must come **before** `BIOCSETIF`. After that the size is fixed, and `read()`
fails with `EINVAL` if your buffer is smaller than `BIOCGBLEN`.

---

## 4. Read frames correctly: the `bpf_hdr` loop (10 min)

This is the bug most first BPF ports have. A Linux `recv()` returns one frame.
A BPF `read()` returns *everything* captured so far, packed like this:

```
| bpf_hdr | frame 1 | pad | bpf_hdr | frame 2 | pad | ...
```

If you treat the buffer as one frame, you will "lose" frames whenever two
arrive close together, and that happens all the time under load. Walk the
buffer instead:

```c
n = read(fd, buf, buflen);
for (off = 0; off + sizeof(struct bpf_hdr) <= n; ) {
   struct bpf_hdr *bh = (struct bpf_hdr *)(buf + off);
   uint8_t *frame = buf + off + bh->bh_hdrlen;         /* NOT sizeof(struct bpf_hdr) */
   handle_frame(frame, bh->bh_caplen);
   off += BPF_WORDALIGN(bh->bh_hdrlen + bh->bh_caplen);
}
```

Two details: use `bh_hdrlen`, not `sizeof`, because the header is padded so the
frame payload ends up aligned. Use `BPF_WORDALIGN` to step to the next record.

If your library's API is "give me one frame" (SOEM's is), keep the buffer and a
read position between calls. `ecx_raw_recv()` in `port/oshw/qnx/nicdrv.c` does
this: it calls `read()` again only when the buffered frames are used up. When
you wait for data with `select()`/`poll()`, check that buffer first. Frames
that are already buffered do not make the file descriptor readable again.

---

## 5. Cross-compile with qcc (5 min)

A minimal CMake toolchain file for QNX 8.0 (`cmake/qnx.nto.toolchain.cmake`
in the repo):

```cmake
set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_C_COMPILER qcc)
set(CMAKE_C_COMPILER_TARGET gcc_nto${QNX_ARCH})     # gcc_ntox86_64 or gcc_ntoaarch64le
set(CMAKE_FIND_ROOT_PATH $ENV{QNX_TARGET} $ENV{QNX_TARGET}/${QNX_ARCH})
```

The socket and BPF ioctl API is in `libsocket` on QNX, so link with `-lsocket`.
Define `_QNX_SOURCE` to get the BSD extensions in the headers.

Build the example:

```bash
qcc -Vgcc_ntox86_64 -D_QNX_SOURCE -Wall -o rawping examples/rawping/rawping.c -lsocket
```

---

## 6. A virtual Ethernet cable from QNX to your host (10 min)

QEMU's `dgram` network backend sends every frame the guest transmits on that
NIC as **one UDP datagram**, and injects every datagram it receives as one
frame. A normal UDP socket on the host becomes the other end of the cable.
No root or TAP device is needed.

Start the echo peer, which swaps the MAC addresses and sends the frame back:

```bash
python3 examples/rawping/echo_peer.py --listen 127.0.0.1:6001
```

Boot the QSTI with a second NIC on that cable. `qemu/run_qnx_ecat.sh` adds
exactly this to the QSTI's normal QEMU command line:

```bash
-netdev dgram,id=ecat0,local.type=inet,local.host=127.0.0.1,local.port=6000,remote.type=inet,remote.host=127.0.0.1,remote.port=6001
-device virtio-net-pci,netdev=ecat0,mac=52:54:00:ec:a7:01
```

```bash
qemu/run_qnx_ecat.sh ~/qnx800/images/qemu/qemu
```

In the guest, the new NIC is the second virtio interface. Bring it up. It needs
no IP address:

```sh
ifconfig -a            # vtnet0 = normal network, vtnet1 = our cable
ifconfig vtnet1 up
```

---

## 7. Run it (5 min)

Copy the binary to the target and run it as root, since `/dev/bpf` is privileged:

```bash
scp -P 2222 rawping root@localhost:/tmp/
ssh -p 2222 root@localhost /tmp/rawping vtnet1 20 20000
```

```
reply seq=0 rtt=... us
...
vtnet1: 20/20 replies, rtt min/avg/max = .../.../... us
```

If you see `timeout` lines, first make sure promiscuous mode is on
(`BIOCPROMISC`). The reply is addressed to the made-up source MAC we wrote,
not to the NIC's own MAC, so a non-promiscuous NIC silently drops it. We hit
exactly this bug while writing this codelab: the peer log showed every frame
echoed, yet `rawping` saw nothing. After that, check: the NIC is up (`ifconfig vtnet1`),
the echo peer is running and printed `echoed ...`, you are root, and the MAC in
the filter matches (the example accepts replies whose destination starts with `02`).

---

## 8. Apply it to a real library: SOEM, the EtherCAT master (10 min)

SOEM's Linux driver maps onto the table in step 3 almost line by line. The
QNX version (`port/oshw/qnx/nicdrv.c`) adds three things beyond `rawping`:

1. **A per-socket receive queue** (`ec_rawqt`) that holds the rest of a BPF
   read, because SOEM's `ecx_inframe()` consumes exactly one frame per call.
2. **`select()` with a 50 µs timeout** in place of Linux `ppoll()`, which skips
   the wait entirely when frames are already queued.
3. **A second transport, `udp:<ip>:<port>`**, the same framing as QEMU dgram.
   It lets the unmodified master talk to the *virtual EtherCAT segment*
   (`sim/ecatsim.py`) from any OS, which is how the repository's CI tests the
   whole stack without QNX or hardware.

The OS layer (`port/osal/qnx/osal.c`) shows one QNX real-time habit worth
copying: create real-time threads with `PTHREAD_EXPLICIT_SCHED` and
`SCHED_FIFO` *in the attributes*. Do not create the thread first and raise its
priority afterwards, or it runs briefly at the wrong priority.

Build and run the full EtherCAT demo against the virtual segment:

```bash
scripts/build_qnx.sh x86_64
python3 sim/ecatsim.py --listen 127.0.0.1:6001 --slaves io,axis,axis    # replaces echo_peer
scp -P 2222 build/qnx-x86_64/install/bin/{slaveinfo,ecat_rt_demo} qemu/target_demo.sh root@localhost:/tmp/
ssh -p 2222 root@localhost /tmp/target_demo.sh vtnet1 10
```

---

## 9. Real-time checklist for raw-Ethernet loops on QNX

- [ ] Filter in BPF, not in your loop (`BIOCSETF`).
- [ ] `BIOCIMMEDIATE` on, or you will see latency equal to "time until the buffer fills".
- [ ] Capture inbound only (`BIOCSDIRECTION`), or your own transmissions come back to you.
- [ ] Walk the `bpf_hdr` records; never assume one frame per `read()`.
- [ ] Sleep to **absolute** deadlines: `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, ...)`.
- [ ] Create the thread as `SCHED_FIFO` via `PTHREAD_EXPLICIT_SCHED` attributes.
- [ ] `mlockall(MCL_CURRENT | MCL_FUTURE)` before the loop starts.
- [ ] Use priority-inheritance mutexes for anything shared with the loop.
- [ ] Optional: `ClockPeriod()` for a finer tick, `ThreadCtl(_NTO_TCTL_RUNMASK, ...)` to pin the loop to a core.
- [ ] Measure: record wake-up latency per cycle and look at p99.9 and max, not the average.

## What you learned

- QNX 8.0 has no `AF_PACKET`; io-sock's `/dev/bpf` is the raw-Ethernet API.
- How to map each `AF_PACKET` call to its BPF equivalent, and why the `bpf_hdr` loop matters.
- How to give a QEMU QNX guest a "physical" Ethernet link to a host script with `-netdev dgram`.
- How to test a real-time fieldbus stack end to end with no hardware.
