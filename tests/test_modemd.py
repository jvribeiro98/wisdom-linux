#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check target/bin/wisdom-modemd with messages that the stock kernel logged."""
import importlib.machinery
import importlib.util
import os
import struct
import sys
import unittest
from unittest import mock

sys.dont_write_bytecode = True
PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../target/bin/wisdom-modemd")
loader = importlib.machinery.SourceFileLoader("wisdom_modemd", PATH)
md = importlib.util.module_from_spec(importlib.util.spec_from_loader("wisdom_modemd", loader))
loader.exec_module(md)


def hexa(text):
    return bytes.fromhex(text)


class Modemd(unittest.TestCase):
    def setUp(self):
        self.lines, self.sent = [], []
        self.nv = bytearray(range(256)) * 16
        self.modem = md.Modem(1, 2, self.nv, self.lines.append)
        patch = mock.patch.object(md.os, "write", lambda fd, d: self.sent.append((fd, d)))
        patch.start()
        self.addCleanup(patch.stop)

    def test_logged_messages(self):
        for text in ("f8eb0d000900010005010380 00", "f8eb0c0008002d00010703 02",
                     "f8eb1000 0c002b14 80010213 01030080"):
            self.modem.on_ipc(hexa(text))
        self.assertEqual(self.lines, ["sim: no card", "radio: radio on"])

    def test_signal(self):
        # the first bytes are logged ones, the log cut the rest
        for dbm, level in ((0x5E, 9), (0x5C, 10), (0x60, 8), (0x62, 7)):
            self.assertEqual((113 - dbm) // 2, level)
        self.assertEqual(md.decode(0x0706, hexa("5e09636300")), ("signal", "-94 dBm, 9 of 31"))
        self.assertEqual(md.decode(0x0706, hexa("7163636300")), ("signal", "none"))

    def test_network(self):
        self.assertEqual(md.decode(0x0803, hexa("020404") + b"00101#"), ("network", "00101"))
        self.assertEqual(md.decode(0x0803, hexa("020104") + b"00000#"), ("network", "none"))
        self.assertEqual(md.decode(0x0805, hexa("0402040005"))[1][:20], "emergency calls only")
        self.assertEqual(md.decode(0x0805, b""), (None, None))

    def test_question_is_as_stock(self):
        # LNK-TX(11): f8 eb 0b 00 07 00 0f 00 05 01 02
        self.modem.sequence = 0x0E
        self.modem.ask(0x0501)
        self.assertEqual(self.sent, [(1, hexa("f8eb0b0007000f00050102"))])
        self.modem.sequence = 0x29
        self.modem.ask(0x0805, b"\xff\x03")
        self.assertEqual(self.sent[1][1], hexa("f8eb0d0009002a00080502ff03"))

    def test_only_questions(self):
        for command, data in md.QUERIES:
            self.modem.ask(command, data)
        self.assertEqual({d[10] for _, d in self.sent}, {md.GET})

    def test_nothing_private(self):
        secret = b"123456789012345"
        for group, index in ((0x0A, 3), (0x0A, 1), (0x05, 5), (0x08, 6), (0x08, 0x0C)):
            m = struct.pack("<H5B", 7 + len(secret), 1, 0, group, index, 2) + secret
            self.modem.on_ipc(md.frame(md.CH_IPC, m))
        self.assertEqual(len(self.lines), 5)
        self.assertNotIn("1234", "".join(self.lines))

    def request(self, command, offset, length, data=b""):
        body = struct.pack("<I2B2I", 14 + len(data), command, 7, offset, length) + data
        self.modem.on_rfs(md.frame(md.CH_RFS, body))

    def test_nv(self):
        self.request(1, 0x10, 4)
        head = struct.pack("<I2BB2I", 19, 1, 7, 1, 0x10, 4)
        self.assertEqual(self.sent[-1], (2, md.frame(md.CH_RFS, head + bytes([16, 17, 18, 19]))))
        self.request(2, 0x10, 2, b"\xaa\xbb")
        self.assertEqual(self.sent[-1][1][4:], struct.pack("<I2BB2I", 15, 2, 7, 1, 0x10, 2))
        self.assertEqual(self.nv[0x10:0x13], b"\xaa\xbb\x12")

    def test_nv_limits(self):
        before = bytes(self.nv)
        self.request(1, len(before), 1)
        self.assertEqual(self.sent[-1][1][10], 0)
        self.request(2, len(before) - 1, 2, b"ab")
        self.request(2, 0, 4, b"ab")
        self.assertEqual(self.sent[-1][1][10], 0)
        self.assertEqual(bytes(self.nv), before)

    def test_nv_in_pieces(self):
        # more than one frame each way, and two requests in one frame
        self.nv += bytes(4096)
        new = bytes(5000)
        body = struct.pack("<I2B2I", 14 + len(new), 2, 1, 8, len(new)) + new
        body += struct.pack("<I2B2I", 14, 1, 2, 0, 5000) + struct.pack("<I2B", 9, 17, 3) + b"abc"
        for i in range(0, len(body), 2044):
            self.assertEqual(self.sent, [])
            self.modem.on_rfs(md.frame(md.CH_RFS, body[i:i + 2044]))
        self.assertEqual(self.nv[8:5008], new)
        self.assertEqual([len(d) for _, d in self.sent], [19, 2048, 2048, 5015 - 2 * 2044 + 4])
        self.assertEqual(b"".join(d[4:] for _, d in self.sent[1:])[15:], bytes(self.nv[:5000]))
        self.assertEqual(self.modem.file, b"")
        with self.assertRaises(ValueError):
            self.modem.on_rfs(md.frame(md.CH_RFS, b"\xff" * 20))
        self.assertEqual(self.modem.file, b"")

    def test_long_frames(self):
        parts = {}

        def piece(flag, data):
            return struct.pack("<2BHB", 0xFB, 245, len(data) + 5, flag) + data
        self.assertIsNone(md.unframe(piece(0x83, b"abc"), 245, parts))
        self.assertEqual(md.unframe(piece(0x03, b"de"), 245, parts), b"abcde")
        self.assertEqual(parts, {})
        for bad in (b"", b"\xf8\xeb", hexa("f8f50400"), hexa("f8eb0900000000"), hexa("00eb0400")):
            with self.assertRaises(ValueError):
                md.unframe(bad, 235, {})


if __name__ == "__main__":
    unittest.main()
