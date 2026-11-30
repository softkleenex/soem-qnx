#!/usr/bin/env python3
"""ecatsim - a virtual EtherCAT segment that speaks raw Ethernet over UDP.

Each UDP datagram carries exactly one Ethernet frame, which is the framing
used by QEMU's ``-netdev dgram`` (and ``-netdev socket,udp=``) backend. Point a
QEMU NIC at this simulator and the guest sees a real EtherCAT segment on that
NIC; or point SOEM's ``udp:<host>:<port>`` transport at it directly.

The simulator models the parts of an EtherCAT Slave Controller (ESC) that a
master touches:

* all datagram commands: APRD/APWR/APRW, FPRD/FPWR/FPRW, BRD/BWR/BRW,
  LRD/LWR/LRW, ARMW/FRMW, with correct working-counter rules and
  auto-increment address handling;
* a 64 KiB register/process-RAM space per slave;
* the SII EEPROM interface (0x0500-0x050F) backed by a generated SII image
  with General, Strings, SyncManager, FMMU and TxPDO/RxPDO categories;
* the AL state machine (INIT/PRE-OP/SAFE-OP/OP/BOOT) including error flag,
  AL status codes and SyncManager configuration checks on PRE-OP -> SAFE-OP;
* FMMU logical->physical mapping with bit granularity;
* DL status / topology bits for a line topology.

Device models attached to the process RAM:

* ``io``   - 8 digital outputs looped back to 8 digital inputs, plus a 16-bit
             counter of process-data cycles seen by the slave;
* ``axis`` - a velocity-controlled servo axis with first-order dynamics
             (controlword/target velocity in, statusword/position/velocity out).

Python 3.8+, standard library only.
"""

from __future__ import annotations

import argparse
import random
import select
import socket
import struct
import sys
import time

ETH_P_ECAT = 0x88A4
ETH_HDR = 14

# Datagram commands
NOP, APRD, APWR, APRW, FPRD, FPWR, FPRW, BRD, BWR, BRW, LRD, LWR, LRW, ARMW, FRMW = range(15)
CMD_NAMES = ["NOP", "APRD", "APWR", "APRW", "FPRD", "FPWR", "FPRW", "BRD", "BWR",
             "BRW", "LRD", "LWR", "LRW", "ARMW", "FRMW"]

# AL states
INIT, PREOP, BOOT, SAFEOP, OP = 0x01, 0x02, 0x03, 0x04, 0x08
STATE_NAMES = {INIT: "INIT", PREOP: "PRE-OP", BOOT: "BOOT", SAFEOP: "SAFE-OP", OP: "OP"}
ALLOWED = {
    INIT: {INIT, PREOP, BOOT},
    PREOP: {INIT, PREOP, SAFEOP},
    SAFEOP: {INIT, PREOP, SAFEOP, OP},
    OP: {INIT, PREOP, SAFEOP, OP},
    BOOT: {INIT, BOOT},
}
# AL status codes (ETG.1000.6)
AL_OK = 0x0000
AL_INVALID_STATE_CHANGE = 0x0011
AL_UNKNOWN_STATE = 0x0012
AL_INVALID_OUTPUT_CONFIG = 0x001D
AL_INVALID_INPUT_CONFIG = 0x001E

# Registers
REG_TYPE = 0x0000
REG_STADR = 0x0010
REG_ALIAS = 0x0012
REG_DLSTAT = 0x0110
REG_ALCTL = 0x0120
REG_ALSTAT = 0x0130
REG_ALSTATCODE = 0x0134
REG_PDICTL = 0x0140
REG_EEPCTL = 0x0502
REG_EEPADR = 0x0504
REG_EEPDAT = 0x0508
REG_FMMU0 = 0x0600
REG_SM0 = 0x0800

EEP_READ = 0x0100
EEP_WRITE = 0x0201
EEP_RELOAD = 0x0300
EEP_CMD_MASK = 0x0700

# Bytes the master may not change (they are status/ID registers).
READ_ONLY = (
    set(range(0x0000, 0x0010))
    | {0x0110, 0x0111}
    | set(range(0x0130, 0x0136))
)

VENDOR_ID = 0x00000ECA  # placeholder ID used only by this simulator


def crc8_sii(data: bytes) -> int:
    """CRC used for the SII configuration area checksum (poly 0x07, init 0xFF)."""
    crc = 0xFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


# --------------------------------------------------------------------------
# SII image builder
# --------------------------------------------------------------------------

class PdoEntry:
    def __init__(self, index, sub, name, dtype, bits):
        self.index, self.sub, self.name, self.dtype, self.bits = index, sub, name, dtype, bits


class Pdo:
    def __init__(self, index, sm, name, entries):
        self.index, self.sm, self.name, self.entries = index, sm, name, entries

    @property
    def bits(self):
        return sum(e.bits for e in self.entries)


class SyncManager:
    def __init__(self, phys, length, ctrl, enable=1):
        self.phys, self.length, self.ctrl, self.enable = phys, length, ctrl, enable

    @property
    def is_output(self):
        # control bits 2..3: 01 = ECAT writes (outputs), 00 = ECAT reads (inputs)
        return (self.ctrl >> 2) & 0x3 == 0x1


def build_sii(name, product, revision, serial, sms, fmmus, txpdos, rxpdos):
    strings = [name, "Simulated"]

    def string_index(s):
        if s not in strings:
            strings.append(s)
        return strings.index(s) + 1

    for p in txpdos + rxpdos:
        string_index(p.name)
        for e in p.entries:
            string_index(e.name)

    words = bytearray(0x80)  # 64-word header
    struct.pack_into("<HHHH", words, 0x00, 0x0004, 0x0000, 0x0000, 0x0000)  # PDI ctl/cfg
    struct.pack_into("<B", words, 0x0E, crc8_sii(bytes(words[0:14])))
    struct.pack_into("<IIII", words, 0x10, VENDOR_ID, product, revision, serial)
    # no mailbox: offsets/sizes 0x18..0x1C stay zero
    struct.pack_into("<HH", words, 0x7C, 0x0001, 0x0001)  # size (1 kbit-1), version

    def category(ctype, payload):
        if len(payload) % 2:
            payload += b"\x00"
        return struct.pack("<HH", ctype, len(payload) // 2) + payload

    out = bytes(words)
    # Strings (10)
    sp = bytes([len(strings)])
    for s in strings:
        b = s.encode("ascii")[:255]
        sp += bytes([len(b)]) + b
    out += category(10, sp)
    # General (30)
    gen = bytearray(32)
    gen[0] = string_index("Simulated")  # group
    gen[3] = 1                          # name -> string 1
    struct.pack_into("<h", gen, 12, 0)  # current on E-bus
    out += category(30, bytes(gen))
    # FMMU (40)
    out += category(40, bytes(fmmus))
    # SyncManager (41)
    smp = b""
    for sm in sms:
        smp += struct.pack("<HHBBBB", sm.phys, sm.length, sm.ctrl, 0, sm.enable, 0)
    out += category(41, smp)

    def pdo_cat(pdos):
        b = b""
        for p in pdos:
            b += struct.pack("<HBBBBH", p.index, len(p.entries), p.sm, 0,
                             string_index(p.name), 0)
            for e in p.entries:
                b += struct.pack("<HBBBBH", e.index, e.sub, string_index(e.name),
                                 e.dtype, e.bits, 0)
        return b

    if txpdos:
        out += category(50, pdo_cat(txpdos))
    if rxpdos:
        out += category(51, pdo_cat(rxpdos))
    out += b"\xff\xff"
    return bytearray(out + b"\xff" * (256 - len(out) % 256))


# --------------------------------------------------------------------------
# Device models
# --------------------------------------------------------------------------

class IoDevice:
    """8 digital outputs wired back to 8 digital inputs + a cycle counter."""

    kind = "io"
    name = "SimIO-8 DO/DI loopback"
    product = 0x00010001
    OUT_ADDR = 0x0F00
    IN_ADDR = 0x1000

    def __init__(self):
        self.sms = [
            SyncManager(self.OUT_ADDR, 1, 0x44),  # SM0: outputs, ECAT write
            SyncManager(self.IN_ADDR, 3, 0x00),   # SM1: inputs, ECAT read
        ]
        self.fmmus = [1, 2]
        self.rxpdos = [Pdo(0x1600, 0, "Outputs", [PdoEntry(0x7000, 1, "DO", 0x0005, 8)])]
        self.txpdos = [Pdo(0x1A00, 1, "Inputs", [PdoEntry(0x6000, 1, "DI", 0x0005, 8),
                                                 PdoEntry(0x6000, 2, "Counter", 0x0006, 16)])]
        self.counter = 0
        self.outputs = 0

    def reset(self, esc):
        self.counter = 0
        self.outputs = 0
        self.update(esc, 0.0, False)

    def on_cycle(self, esc, dt, operational):
        self.counter = (self.counter + 1) & 0xFFFF
        self.update(esc, dt, operational)

    def update(self, esc, dt, operational):
        if operational:
            self.outputs = esc.mem[self.OUT_ADDR]
        else:
            self.outputs = 0  # outputs are held safe outside OP
        struct.pack_into("<BH", esc.mem, self.IN_ADDR, self.outputs, self.counter)

    def describe(self):
        return f"out=0x{self.outputs:02X} in=0x{self.outputs:02X} cnt={self.counter}"


class AxisDevice:
    """Velocity-controlled servo axis with a first-order velocity loop."""

    kind = "axis"
    name = "SimAxis velocity drive"
    product = 0x00020001
    OUT_ADDR = 0x1100
    IN_ADDR = 0x1180
    TAU = 0.05         # s, velocity time constant
    VMAX = 1_000_000   # counts/s

    def __init__(self):
        self.sms = [
            SyncManager(self.OUT_ADDR, 6, 0x64),   # SM0: outputs (ECAT write, watchdog)
            SyncManager(self.IN_ADDR, 10, 0x20),   # SM1: inputs (ECAT read, IRQ)
        ]
        self.fmmus = [1, 2]
        self.rxpdos = [Pdo(0x1600, 0, "Command", [
            PdoEntry(0x6040, 0, "Controlword", 0x0006, 16),
            PdoEntry(0x60FF, 0, "Target velocity", 0x0004, 32)])]
        self.txpdos = [Pdo(0x1A00, 1, "Feedback", [
            PdoEntry(0x6041, 0, "Statusword", 0x0006, 16),
            PdoEntry(0x6064, 0, "Position actual", 0x0004, 32),
            PdoEntry(0x606C, 0, "Velocity actual", 0x0004, 32)])]
        self.pos = 0.0
        self.vel = 0.0
        self.target = 0
        self.enabled = False

    def reset(self, esc):
        self.pos = self.vel = 0.0
        self.target = 0
        self.enabled = False
        self.update(esc, 0.0, False)

    def on_cycle(self, esc, dt, operational):
        self.update(esc, dt, operational)

    def update(self, esc, dt, operational):
        cw, tv = struct.unpack_from("<Hi", esc.mem, self.OUT_ADDR)
        self.enabled = operational and bool(cw & 0x0001)
        self.target = max(-self.VMAX, min(self.VMAX, tv)) if self.enabled else 0
        if dt > 0:
            dt = min(dt, 0.1)
            self.vel += (self.target - self.vel) * (1.0 - pow(2.718281828, -dt / self.TAU))
            self.pos += self.vel * dt
        sw = 0x0001 if self.enabled else 0x0000
        if self.enabled and abs(self.target - self.vel) < 0.01 * max(1, abs(self.target)):
            sw |= 0x0400  # target reached
        pos = ((int(self.pos) + 2**31) % 2**32) - 2**31
        struct.pack_into("<Hii", esc.mem, self.IN_ADDR, sw, pos, int(self.vel))

    def describe(self):
        return (f"{'EN ' if self.enabled else 'DIS'} tgt={self.target:+8d} "
                f"vel={int(self.vel):+8d} pos={int(self.pos):+11d}")


DEVICE_TYPES = {"io": IoDevice, "axis": AxisDevice}


# --------------------------------------------------------------------------
# EtherCAT slave controller
# --------------------------------------------------------------------------

class Esc:
    FMMU_COUNT = 8
    SM_COUNT = 8

    def __init__(self, position, device, last=False, serial=0):
        self.position = position
        self.device = device
        self.last = last
        self.mem = bytearray(0x10000)
        self.eeprom = build_sii(device.name, device.product, 1, serial, device.sms,
                                device.fmmus, device.txpdos, device.rxpdos)
        self.state = INIT
        self.last_cycle = None
        self.cycles = 0
        self.power_on()

    # -- register helpers --------------------------------------------------
    def u16(self, addr):
        return struct.unpack_from("<H", self.mem, addr)[0]

    def set_u16(self, addr, v):
        struct.pack_into("<H", self.mem, addr, v & 0xFFFF)

    def power_on(self):
        m = self.mem
        m[0x0000] = 0xCA          # ESC type (simulated)
        m[0x0001] = 0x01          # revision
        self.set_u16(0x0002, 1)   # build
        m[0x0004] = self.FMMU_COUNT
        m[0x0005] = self.SM_COUNT
        m[0x0006] = 8             # process RAM, KiB
        m[0x0007] = 0x0F          # ports 0/1 used (EBUS/MII)
        self.set_u16(0x0008, 0x0000)  # no DC support
        dl = 0x0001 | 0x0010 | 0x0200 | 0x1000 | 0x4000   # PDI ok, port0 link+comm, p2/p3 closed
        dl |= 0x0400 if self.last else (0x0020 | 0x0800)  # port1 closed (end) or open
        self.set_u16(REG_DLSTAT, dl)
        self.set_u16(REG_ALSTAT, INIT)
        self.set_u16(REG_ALSTATCODE, AL_OK)
        self.set_u16(REG_PDICTL, 0x0004)  # digital I/O PDI
        self.set_u16(REG_EEPCTL, 0x0000)
        self.device.reset(self)

    def configured_address(self):
        return self.u16(REG_STADR)

    # -- memory access with side effects ------------------------------------
    def read(self, ado, length):
        end = min(ado + length, 0x10000)
        data = bytes(self.mem[ado:end])
        return data + b"\x00" * (length - len(data))

    def write(self, ado, data):
        end = min(ado + len(data), 0x10000)
        n = end - ado
        if n <= 0:
            return
        saved = {a: self.mem[a] for a in range(ado, end) if a in READ_ONLY}
        old_eepctl = self.u16(REG_EEPCTL)
        self.mem[ado:end] = data[:n]
        for a, v in saved.items():
            self.mem[a] = v
        if ado <= REG_ALCTL + 1 and end > REG_ALCTL:
            self.al_control(self.u16(REG_ALCTL))
        if ado <= REG_EEPCTL + 1 and end > REG_EEPCTL:
            self.eeprom_command(old_eepctl)

    # -- SII EEPROM interface -------------------------------------------------
    def eeprom_command(self, old):
        ctl = self.u16(REG_EEPCTL)
        cmd = ctl & EEP_CMD_MASK
        addr = struct.unpack_from("<I", self.mem, REG_EEPADR)[0] & 0xFFFF
        status = 0x0000  # 4-byte reads, never busy, no errors
        if cmd == (EEP_READ & EEP_CMD_MASK):
            base = addr * 2
            chunk = bytes(self.eeprom[base:base + 4])
            chunk += b"\xff" * (4 - len(chunk))
            self.mem[REG_EEPDAT:REG_EEPDAT + 4] = chunk
        elif cmd == (EEP_WRITE & EEP_CMD_MASK):
            base = addr * 2
            if base + 2 <= len(self.eeprom):
                self.eeprom[base:base + 2] = self.mem[REG_EEPDAT:REG_EEPDAT + 2]
        # NOP / RELOAD: nothing to do; writing NOP also clears error bits
        self.set_u16(REG_EEPCTL, status)

    # -- AL state machine -----------------------------------------------------
    def al_control(self, value):
        req = value & 0x0F
        ack = value & 0x10
        status = self.u16(REG_ALSTAT)
        if (status & 0x10) and not ack and req != INIT:
            return  # error pending: only INIT or an acknowledge is accepted
        if req not in STATE_NAMES:
            self.al_error(AL_UNKNOWN_STATE)
            return
        if req not in ALLOWED[self.state]:
            self.al_error(AL_INVALID_STATE_CHANGE)
            return
        if req == SAFEOP and self.state == PREOP:
            code = self.check_pd_config()
            if code:
                self.al_error(code)
                return
        if req == INIT:
            for a in range(REG_FMMU0, REG_FMMU0 + 16 * self.FMMU_COUNT):
                self.mem[a] = 0
        self.state = req
        self.set_u16(REG_ALSTAT, req)
        self.set_u16(REG_ALSTATCODE, AL_OK)
        if req != OP:
            self.device.update(self, 0.0, False)

    def al_error(self, code):
        self.set_u16(REG_ALSTAT, self.state | 0x10)
        self.set_u16(REG_ALSTATCODE, code)

    def check_pd_config(self):
        """Verify the master programmed the process-data SyncManagers as in SII."""
        for n, sm in enumerate(self.device.sms):
            phys, length, ctrl, _st, act, _pdi = struct.unpack_from("<HHBBBB", self.mem, REG_SM0 + 8 * n)
            ok = phys == sm.phys and length == sm.length and (act & 1) == 1 \
                and ((ctrl >> 2) & 3) == ((sm.ctrl >> 2) & 3)
            if not ok:
                return AL_INVALID_OUTPUT_CONFIG if sm.is_output else AL_INVALID_INPUT_CONFIG
        return 0

    # -- logical addressing ---------------------------------------------------
    def fmmus(self):
        for i in range(self.FMMU_COUNT):
            (lstart, length, lsbit, lebit, pstart, psbit, ftype, act) = struct.unpack_from(
                "<IHBBHBBB", self.mem, REG_FMMU0 + 16 * i)
            if act & 1 and length:
                yield lstart, length, lsbit, lebit, pstart, psbit, ftype

    def logical(self, cmd, laddr, incoming, outgoing):
        """Process a logical datagram. Returns the WKC increment."""
        inc = 0
        dlen = len(incoming)
        for lstart, length, lsbit, lebit, pstart, psbit, ftype in self.fmmus():
            lbit0 = lstart * 8 + lsbit
            lbit1 = (lstart + length - 1) * 8 + lebit  # inclusive
            fbit0 = laddr * 8
            fbit1 = (laddr + dlen) * 8 - 1
            lo, hi = max(lbit0, fbit0), min(lbit1, fbit1)
            if lo > hi:
                continue
            pbase = pstart * 8 + psbit - lbit0
            do_read = (ftype & 1) and cmd in (LRD, LRW)
            do_write = (ftype & 2) and cmd in (LWR, LRW)
            if not (do_read or do_write):
                continue
            aligned = (lo % 8 == 0) and ((hi + 1) % 8 == 0) and (pbase % 8 == 0)
            if aligned:
                f0, f1 = lo // 8 - laddr, (hi + 1) // 8 - laddr
                p0 = (lo + pbase) // 8
                if do_read:
                    outgoing[f0:f1] = self.mem[p0:p0 + (f1 - f0)]
                if do_write:
                    self.mem[p0:p0 + (f1 - f0)] = incoming[f0:f1]
            else:
                for bit in range(lo, hi + 1):
                    fb = bit - fbit0
                    pb = bit + pbase
                    if do_read:
                        v = (self.mem[pb >> 3] >> (pb & 7)) & 1
                        outgoing[fb >> 3] = (outgoing[fb >> 3] & ~(1 << (fb & 7))) | (v << (fb & 7))
                    if do_write:
                        v = (incoming[fb >> 3] >> (fb & 7)) & 1
                        self.mem[pb >> 3] = (self.mem[pb >> 3] & ~(1 << (pb & 7))) | (v << (pb & 7))
            if do_read:
                inc |= 1
            if do_write:
                inc |= 2
        if cmd == LRW:
            return (1 if inc & 1 else 0) + (2 if inc & 2 else 0)
        return 1 if inc else 0

    def process_cycle(self):
        now = time.monotonic()
        dt = 0.0 if self.last_cycle is None else now - self.last_cycle
        self.last_cycle = now
        self.cycles += 1
        self.device.on_cycle(self, dt, self.state == OP)


# --------------------------------------------------------------------------
# Segment: frame processing
# --------------------------------------------------------------------------

class Segment:
    def __init__(self, kinds, loss=0.0, seed=None, log=None):
        self.slaves = []
        for i, k in enumerate(kinds):
            dev = DEVICE_TYPES[k]()
            self.slaves.append(Esc(i, dev, last=(i == len(kinds) - 1), serial=1000 + i))
        self.loss = loss
        self.rng = random.Random(seed)
        self.log = log
        self.frames_in = 0
        self.frames_out = 0
        self.frames_dropped = 0

    def process_frame(self, frame: bytes):
        """Process one Ethernet frame. Returns the returned frame or None."""
        if len(frame) < ETH_HDR + 2:
            return None
        if struct.unpack_from("!H", frame, 12)[0] != ETH_P_ECAT:
            return None
        self.frames_in += 1
        buf = bytearray(frame)
        hdr = struct.unpack_from("<H", buf, ETH_HDR)[0]
        elen, etype = hdr & 0x07FF, (hdr >> 12) & 0x0F
        if etype != 1:
            return None
        # locate datagrams once
        dgs = []
        off = ETH_HDR + 2
        end = min(len(buf), ETH_HDR + 2 + elen)
        while off + 12 <= end:
            lenf = struct.unpack_from("<H", buf, off + 6)[0]
            dlen = lenf & 0x07FF
            if off + 10 + dlen + 2 > end:
                break
            dgs.append((off, dlen))
            off += 10 + dlen + 2
            if not lenf & 0x8000:
                break
        pd_seen = set()
        for esc in self.slaves:
            for off, dlen in dgs:
                if self.process_datagram(esc, buf, off, dlen):
                    pd_seen.add(esc.position)
        for esc in self.slaves:
            if esc.position in pd_seen:
                esc.process_cycle()
        if self.loss and self.rng.random() < self.loss:
            self.frames_dropped += 1
            return None
        buf[6] |= 0x02  # first slave sets the locally-administered bit on return
        self.frames_out += 1
        return bytes(buf)

    def process_datagram(self, esc, buf, off, dlen):
        """Let one slave process one datagram in place. Returns True for PD."""
        cmd = buf[off]
        dstart = off + 10
        wkc_off = dstart + dlen
        adp, ado = struct.unpack_from("<HH", buf, off + 2)
        wkc = struct.unpack_from("<H", buf, wkc_off)[0]
        data = buf[dstart:wkc_off]
        inc = 0
        is_pd = False

        if cmd in (APRD, APWR, APRW, ARMW):
            addressed = adp == 0
            struct.pack_into("<H", buf, off + 2, (adp + 1) & 0xFFFF)
        elif cmd in (FPRD, FPWR, FPRW, FRMW):
            addressed = adp == esc.configured_address()
        elif cmd in (BRD, BWR, BRW):
            addressed = True
        else:
            addressed = False

        if cmd in (APRD, FPRD) and addressed:
            buf[dstart:wkc_off] = esc.read(ado, dlen)
            inc = 1
        elif cmd in (APWR, FPWR, BWR) and addressed:
            esc.write(ado, bytes(data))
            inc = 1
        elif cmd in (APRW, FPRW) and addressed:
            old = esc.read(ado, dlen)
            esc.write(ado, bytes(data))
            buf[dstart:wkc_off] = old
            inc = 3
        elif cmd == BRD:
            cur = esc.read(ado, dlen)
            buf[dstart:wkc_off] = bytes(a | b for a, b in zip(data, cur))
            inc = 1
        elif cmd == BRW:
            cur = esc.read(ado, dlen)
            esc.write(ado, bytes(data))
            buf[dstart:wkc_off] = bytes(a | b for a, b in zip(data, cur))
            inc = 3
        elif cmd in (ARMW, FRMW):
            if addressed:
                buf[dstart:wkc_off] = esc.read(ado, dlen)
            else:
                esc.write(ado, bytes(data))
            inc = 1
        elif cmd in (LRD, LWR, LRW):
            laddr = struct.unpack_from("<I", buf, off + 2)[0]
            outgoing = bytearray(data)
            inc = esc.logical(cmd, laddr, bytes(data), outgoing)
            buf[dstart:wkc_off] = outgoing
            is_pd = True

        if inc:
            struct.pack_into("<H", buf, wkc_off, (wkc + inc) & 0xFFFF)
        if self.log and inc and not is_pd:
            self.log(f"  slave {esc.position + 1} {CMD_NAMES[cmd]} ado=0x{ado:04X} len={dlen} wkc+{inc}")
        return is_pd

    def status_line(self):
        parts = []
        for esc in self.slaves:
            st = esc.u16(REG_ALSTAT)
            name = STATE_NAMES.get(st & 0x0F, "?")
            if st & 0x10:
                name += f"!{esc.u16(REG_ALSTATCODE):04X}"
            parts.append(f"[{esc.position + 1}:{esc.device.kind} {name:7s} {esc.device.describe()}]")
        return " ".join(parts)


def parse_hostport(s):
    host, _, port = s.rpartition(":")
    return (host or "127.0.0.1", int(port))


def serve(args):
    kinds = [k.strip() for k in args.slaves.split(",") if k.strip()]
    for k in kinds:
        if k not in DEVICE_TYPES:
            sys.exit(f"unknown slave type '{k}' (choose from {', '.join(DEVICE_TYPES)})")
    log = (lambda m: print(m, flush=True)) if args.verbose else None
    seg = Segment(kinds, loss=args.loss, seed=args.seed, log=log)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(parse_hostport(args.listen))
    peer = parse_hostport(args.peer) if args.peer else None
    print(f"ecatsim: {len(kinds)} slave(s) [{', '.join(kinds)}] listening on "
          f"udp://{args.listen}" + (f", replying to {args.peer}" if peer else ""), flush=True)
    next_status = time.monotonic() + args.status if args.status > 0 else None
    try:
        while True:
            timeout = 0.2
            if next_status:
                timeout = max(0.0, min(timeout, next_status - time.monotonic()))
            r, _, _ = select.select([sock], [], [], timeout)
            if r:
                frame, src = sock.recvfrom(2048)
                reply = seg.process_frame(frame)
                if reply is not None:
                    sock.sendto(reply, peer or src)
            if next_status and time.monotonic() >= next_status:
                print(f"{seg.frames_in:8d} frames | {seg.status_line()}", flush=True)
                next_status += args.status
    except KeyboardInterrupt:
        print(f"\necatsim: {seg.frames_in} frames in, {seg.frames_out} out, "
              f"{seg.frames_dropped} dropped")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--listen", default="127.0.0.1:6001",
                    help="UDP address to receive frames on (default 127.0.0.1:6001)")
    ap.add_argument("--peer", default=None,
                    help="send replies here instead of to the sender (e.g. QEMU's local port)")
    ap.add_argument("--slaves", default="io,axis",
                    help="comma separated slave types in line order: io, axis (default io,axis)")
    ap.add_argument("--status", type=float, default=1.0,
                    help="print a status line every N seconds (0 = off)")
    ap.add_argument("--loss", type=float, default=0.0,
                    help="probability of dropping a returned frame (fault injection)")
    ap.add_argument("--seed", type=int, default=None, help="random seed for --loss")
    ap.add_argument("-v", "--verbose", action="store_true", help="log non-process-data accesses")
    serve(ap.parse_args(argv))


if __name__ == "__main__":
    main()
