#!/usr/bin/env python3
"""Unit tests for ecatsim (python3 -m unittest sim/test_ecatsim.py)."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ecatsim as es  # noqa: E402

SRC_MAC = bytes([0x01, 0x01, 0x01, 0x01, 0x01, 0x01])


def datagram(cmd, adp, ado, data, more=False, idx=0):
    lenf = len(data) | (0x8000 if more else 0)
    return struct.pack("<BBHHHH", cmd, idx, adp, ado, lenf, 0) + bytes(data) + b"\x00\x00"


def logical_datagram(cmd, laddr, data, more=False, idx=0):
    lenf = len(data) | (0x8000 if more else 0)
    return struct.pack("<BBIHH", cmd, idx, laddr, lenf, 0) + bytes(data) + b"\x00\x00"


def frame(*dgs):
    payload = b"".join(dgs)
    return (b"\xff" * 6 + SRC_MAC + struct.pack("!H", es.ETH_P_ECAT)
            + struct.pack("<H", len(payload) | 0x1000) + payload)


def parse(reply):
    """Return [(cmd, adp, ado, data, wkc)] from a returned frame."""
    out = []
    off = 16
    while True:
        cmd, _idx, adp, ado, lenf, _irq = struct.unpack_from("<BBHHHH", reply, off)
        n = lenf & 0x7FF
        data = reply[off + 10:off + 10 + n]
        wkc = struct.unpack_from("<H", reply, off + 10 + n)[0]
        out.append((cmd, adp, ado, data, wkc))
        off += 12 + n
        if not lenf & 0x8000:
            return out


class SegmentTest(unittest.TestCase):
    def setUp(self):
        self.seg = es.Segment(["io", "axis", "axis"])

    def send(self, *dgs):
        reply = self.seg.process_frame(frame(*dgs))
        self.assertIsNotNone(reply)
        return parse(reply)

    def configure_addresses(self):
        for i in range(3):
            self.send(datagram(es.APWR, (-i) & 0xFFFF, es.REG_STADR, struct.pack("<H", 0x1001 + i)))

    def test_non_ecat_frames_are_ignored(self):
        f = bytearray(frame(datagram(es.BRD, 0, 0, b"\x00\x00")))
        f[12:14] = b"\x08\x00"
        self.assertIsNone(self.seg.process_frame(bytes(f)))

    def test_brd_counts_slaves(self):
        (_, _, _, data, wkc), = self.send(datagram(es.BRD, 0, es.REG_TYPE, b"\x00\x00"))
        self.assertEqual(wkc, 3)
        self.assertEqual(data[0], 0xCA)

    def test_return_sets_local_admin_bit(self):
        reply = self.seg.process_frame(frame(datagram(es.BRD, 0, 0, b"\x00")))
        self.assertEqual(reply[6], SRC_MAC[0] | 0x02)

    def test_auto_increment_addressing(self):
        # ADP = -1 addresses the second slave; ADP is incremented by every slave
        (_, adp, _, data, wkc), = self.send(datagram(es.APRD, 0xFFFF, es.REG_TYPE, b"\x00"))
        self.assertEqual(wkc, 1)
        self.assertEqual(adp, (0xFFFF + 3) & 0xFFFF)
        # ADP beyond the last slave: nobody answers
        (_, _, _, _, wkc), = self.send(datagram(es.APRD, 0xFFFC, es.REG_TYPE, b"\x00"))
        self.assertEqual(wkc, 0)

    def test_configured_address_and_fprw(self):
        self.configure_addresses()
        (_, _, _, data, wkc), = self.send(datagram(es.FPRD, 0x1002, es.REG_STADR, b"\x00\x00"))
        self.assertEqual((wkc, struct.unpack("<H", data)[0]), (1, 0x1002))
        (_, _, _, data, wkc), = self.send(datagram(es.FPRW, 0x1003, 0x0F80, b"\xAB"))
        self.assertEqual((wkc, data), (3, b"\x00"))
        (_, _, _, data, _), = self.send(datagram(es.FPRD, 0x1003, 0x0F80, b"\x00"))
        self.assertEqual(data, b"\xAB")

    def test_read_only_registers_are_protected(self):
        self.send(datagram(es.BWR, 0, es.REG_ALSTAT, b"\x08\x00"))
        (_, _, _, data, _), = self.send(datagram(es.APRD, 0, es.REG_ALSTAT, b"\x00\x00"))
        self.assertEqual(struct.unpack("<H", data)[0], es.INIT)

    def test_multiple_datagrams_in_one_frame(self):
        res = self.send(datagram(es.BRD, 0, es.REG_TYPE, b"\x00", more=True),
                        datagram(es.APRD, 0, es.REG_TYPE, b"\x00", more=True),
                        datagram(es.NOP, 0, 0, b"\x00\x00"))
        self.assertEqual([r[4] for r in res], [3, 1, 0])

    def read_sii_word(self, adp, word):
        self.send(datagram(es.APWR, adp, es.REG_EEPCTL, struct.pack("<HHH", es.EEP_READ, word, 0)))
        (_, _, _, st, _), = self.send(datagram(es.APRD, adp, es.REG_EEPCTL, b"\x00\x00"))
        self.assertEqual(struct.unpack("<H", st)[0] & 0x8000, 0)  # not busy
        (_, _, _, data, _), = self.send(datagram(es.APRD, adp, es.REG_EEPDAT, b"\x00" * 4))
        return struct.unpack("<I", data)[0]

    def test_sii_identity(self):
        self.assertEqual(self.read_sii_word(0, 0x0008), es.VENDOR_ID)
        self.assertEqual(self.read_sii_word(0, 0x000A), es.IoDevice.product)
        self.assertEqual(self.read_sii_word(0xFFFF, 0x000A), es.AxisDevice.product)
        self.assertEqual(self.read_sii_word(0xFFFE, 0x000E), 1002)  # serial of slave 3

    def test_sii_checksum(self):
        e = self.seg.slaves[0].eeprom
        self.assertEqual(es.crc8_sii(bytes(e[0:14])), e[14])

    def set_state(self, adp, state):
        self.send(datagram(es.APWR, adp, es.REG_ALCTL, struct.pack("<H", state)))
        (_, _, _, data, _), = self.send(datagram(es.APRD, adp, es.REG_ALSTAT, b"\x00" * 6))
        st, _, code = struct.unpack("<HHH", data)
        return st, code

    def test_state_machine(self):
        self.assertEqual(self.set_state(0, es.OP), (es.INIT | 0x10, es.AL_INVALID_STATE_CHANGE))
        # error pending: a plain request is ignored, an acknowledged one is accepted
        self.assertEqual(self.set_state(0, es.PREOP)[0], es.INIT | 0x10)
        self.assertEqual(self.set_state(0, es.PREOP | 0x10), (es.PREOP, es.AL_OK))
        # SAFE-OP needs correctly programmed SyncManagers
        st, code = self.set_state(0, es.SAFEOP)
        self.assertEqual((st, code), (es.PREOP | 0x10, es.AL_INVALID_OUTPUT_CONFIG))
        self.program_io_sms(0)
        self.assertEqual(self.set_state(0, es.SAFEOP | 0x10), (es.SAFEOP, es.AL_OK))
        self.assertEqual(self.set_state(0, es.OP), (es.OP, es.AL_OK))
        self.assertEqual(self.set_state(0, es.INIT), (es.INIT, es.AL_OK))

    def program_io_sms(self, adp):
        sm0 = struct.pack("<HHBBBB", 0x0F00, 1, 0x44, 0, 1, 0)
        sm1 = struct.pack("<HHBBBB", 0x1000, 3, 0x00, 0, 1, 0)
        self.send(datagram(es.APWR, adp, es.REG_SM0, sm0 + sm1))

    def map_io(self, adp, out_bitoff=0):
        # FMMU0: logical byte 0 (bit offset out_bitoff) -> outputs, FMMU1: logical 4..6 <- inputs
        if out_bitoff:
            f0 = struct.pack("<IHBBHBBB3x", 0, 2, out_bitoff, out_bitoff - 1, 0x0F00, 0, 2, 1)
        else:
            f0 = struct.pack("<IHBBHBBB3x", 0, 1, 0, 7, 0x0F00, 0, 2, 1)
        f1 = struct.pack("<IHBBHBBB3x", 4, 3, 0, 7, 0x1000, 0, 1, 1)
        self.send(datagram(es.APWR, adp, es.REG_FMMU0, f0 + f1))

    def go_op(self, adp):
        self.set_state(adp, es.PREOP)
        self.program_io_sms(adp)
        self.set_state(adp, es.SAFEOP)
        self.set_state(adp, es.OP)

    def test_lrw_process_data_loopback(self):
        self.map_io(0)
        self.go_op(0)
        (_, _, _, data, wkc), = self.send(logical_datagram(es.LRW, 0, b"\x5A" + b"\x00" * 6))
        self.assertEqual(wkc, 3)  # read + write FMMU of slave 1 only
        self.assertEqual(data[0], 0x5A)          # outputs untouched
        # like a real slave, inputs are sampled before this frame's outputs are
        # applied: the loopback shows up one cycle later
        self.assertEqual(data[4], 0x00)
        (_, _, _, data, wkc), = self.send(logical_datagram(es.LRW, 0, b"\x5A" + b"\x00" * 6))
        self.assertEqual(data[4], 0x5A)          # inputs = looped-back outputs
        self.assertEqual(struct.unpack_from("<H", data, 5)[0], 1)  # cycles completed
        (_, _, _, data, wkc), = self.send(logical_datagram(es.LRD, 4, b"\x00" * 3))
        self.assertEqual((wkc, data[0]), (1, 0x5A))
        (_, _, _, _, wkc), = self.send(logical_datagram(es.LWR, 0, b"\x00"))
        self.assertEqual(wkc, 1)

    def test_outputs_are_safe_outside_op(self):
        self.map_io(0)
        self.set_state(0, es.PREOP)
        self.program_io_sms(0)
        self.set_state(0, es.SAFEOP)
        (_, _, _, data, _), = self.send(logical_datagram(es.LRW, 0, b"\xFF" + b"\x00" * 6))
        self.assertEqual(data[4], 0x00)

    def test_bit_granular_fmmu(self):
        # outputs mapped at logical bit 4 of byte 0 .. bit 3 of byte 1
        self.map_io(0, out_bitoff=4)
        self.go_op(0)
        self.send(logical_datagram(es.LRW, 0, bytes([0xA0, 0x0B]) + b"\x00" * 5))
        self.assertEqual(self.seg.slaves[0].mem[0x0F00], 0xBA)

    def test_axis_dynamics(self):
        adp = 0xFFFF  # slave 2
        sms = (struct.pack("<HHBBBB", 0x1100, 6, 0x64, 0, 1, 0)
               + struct.pack("<HHBBBB", 0x1180, 10, 0x20, 0, 1, 0))
        f0 = struct.pack("<IHBBHBBB3x", 0, 6, 0, 7, 0x1100, 0, 2, 1)
        f1 = struct.pack("<IHBBHBBB3x", 6, 10, 0, 7, 0x1180, 0, 1, 1)
        self.set_state(adp, es.PREOP)
        self.send(datagram(es.APWR, adp, es.REG_SM0, sms))
        self.send(datagram(es.APWR, adp, es.REG_FMMU0, f0 + f1))
        self.set_state(adp, es.SAFEOP)
        self.set_state(adp, es.OP)
        axis = self.seg.slaves[1]
        cmd = struct.pack("<Hi", 1, 10000) + b"\x00" * 10
        self.send(logical_datagram(es.LRW, 0, cmd))
        for _ in range(10):  # advance the model by 1 s (20 time constants)
            axis.device.update(axis, 0.1, True)
        (_, _, _, data, _), = self.send(logical_datagram(es.LRW, 0, cmd))
        sw, pos, vel = struct.unpack_from("<Hii", data, 6)
        self.assertTrue(sw & 0x0001)
        self.assertTrue(sw & 0x0400)
        self.assertAlmostEqual(vel, 10000, delta=50)
        self.assertGreater(pos, 9000)

    def test_frmw_distributes_value(self):
        self.configure_addresses()
        (_, _, _, data, wkc), = self.send(datagram(es.FRMW, 0x1001, 0x0F90, b"\x00\x00\x00\x00"))
        self.assertEqual(wkc, 3)

    def test_loss_injection(self):
        seg = es.Segment(["io"], loss=1.0, seed=1)
        self.assertIsNone(seg.process_frame(frame(datagram(es.BRD, 0, 0, b"\x00"))))
        self.assertEqual(seg.frames_dropped, 1)


if __name__ == "__main__":
    unittest.main()
