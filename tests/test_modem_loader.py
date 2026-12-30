#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check target/bin/wisdom-modem with a made-up image and a pretended driver."""
import importlib.machinery
import importlib.util
import io
import os
import struct
import sys
import types
import unittest
from unittest import mock

try:
    import fcntl  # noqa: F401
except ImportError:                     # Windows
    sys.modules["fcntl"] = types.SimpleNamespace(ioctl=None)
sys.dont_write_bytecode = True
PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../target/bin/wisdom-modem")
loader = importlib.machinery.SourceFileLoader("wisdom_modem", PATH)
wm = importlib.util.module_from_spec(importlib.util.spec_from_loader("wisdom_modem", loader))
loader.exec_module(wm)

# offsets as in the stock log, sizes made small
TOC = {"BOOT": (0x200, 0x40000000, 0x40), "MAIN": (0x240, 0x40010000, 0x300000),
       "VSS": (0x300240, 0x46900000, 0x80), "NV": (0, 0x46300000, 0x100)}


def image(toc=TOC, magic=b"TOC"):
    head = struct.pack("<12s5I", magic, 0, 0, 0x200, 0, len(toc))
    for i, (name, (b, m, n)) in enumerate(toc.items()):
        head += struct.pack("<12s5I", name.encode(), b, m, n, 0, i + 1)
    out = bytearray(head.ljust(0x200, b"\0"))
    for i, (name, (b, m, n)) in enumerate(toc.items()):
        if name != "NV":
            out[b:b + n] = bytes([i + 1]) * n
    return io.BytesIO(out)


class Loader(unittest.TestCase):
    def test_toc(self):
        parts = wm.read_toc(image())
        self.assertEqual(parts["MAIN"], (0x240, 0x10000, 0x300000))
        self.assertEqual(parts["NV"], (0, 0x6300000, 0x100))

    def test_bad_images(self):
        def but(name, entry):
            return {**TOC, name: entry}
        for f in (image(magic=b"ELF"), io.BytesIO(b"TOC\0"),
                  image({k: v for k, v in TOC.items() if k != "VSS"}),
                  image(but("MAIN", (0x240, 0x40020000, 0x10))),
                  image(but("BOOT", (0x200, 0x40000000, 0))),
                  image(but("BOOT", (0x200, 0x40000000, 0x10001))),
                  image(but("VSS", (0x240, 0x46900000, 0x700001)))):
            with self.assertRaises(ValueError):
                wm.read_toc(f)

    def test_cut_image(self):
        with self.assertRaises(ValueError):
            wm.read_part(io.BytesIO(b"abc"), 0, 4, "MAIN")

    def test_ioctl_numbers(self):
        def ioc(d, nr, size):
            return d << 30 | size << 16 | ord("W") << 8 | nr
        self.assertEqual((wm.PREPARE, wm.START, wm.XCHG, wm.WAIT),
                         (ioc(0, 0x40, 0), ioc(1, 0x41, 8), ioc(3, 0x42, 8), ioc(0, 0x43, 0)))

    def run_boot(self, answers):
        f = image()
        parts = wm.read_toc(f)
        data = {n: wm.read_part(f, p[0], p[2], n) for n, p in parts.items() if n != "NV"}
        data["NV"] = b"\x99" * 0x100
        log, memory = [], {}

        def ioctl(fd, nr, arg=None):
            log.append((nr, arg))
            if nr == wm.XCHG:
                request = struct.unpack("<2I", arg)[0]
                return struct.pack("<2I", request, answers[request])
            return 0

        def pwrite(fd, buf, offset):    # short writes, as a kernel may do
            n = min(len(buf), 0x50000)
            log.append(("write", offset))
            memory[offset] = bytes(buf[:n])
            return n

        with mock.patch.object(wm.fcntl, "ioctl", ioctl), \
             mock.patch.object(wm.os, "pwrite", pwrite, create=True), \
             mock.patch.object(wm.os, "sched_getaffinity", lambda p: {0, 1, 2}, create=True), \
             mock.patch.object(wm.os, "sched_setaffinity",
                               lambda p, s: log.append(("cpus", s)), create=True), \
             mock.patch("builtins.print"):
            try:
                wm.boot(3, parts, data)
            finally:
                self.log, self.memory, self.data, self.parts = log, memory, data, parts

    def test_boot(self):
        self.run_boot({0x900D: 0xA00D, 0x9F00: 0xAF00})
        for name, (_, place, size) in self.parts.items():
            got = b"".join(v for k, v in sorted(self.memory.items()) if place <= k < place + size)
            self.assertEqual(got, self.data[name], name)
        steps = [s for s in self.log if s[0] != "write"]
        self.assertEqual(self.log[0][0], wm.PREPARE)
        self.assertEqual(steps[1], ("cpus", {1, 2}))
        self.assertEqual(steps[2], (wm.START, struct.pack("<2I", 0x40, 0x300000)))
        self.assertEqual([s[0] for s in steps[3:]], [wm.XCHG, wm.XCHG, wm.WAIT])

    def test_wrong_answer_stops(self):
        with self.assertRaises(ValueError):
            self.run_boot({0x900D: 0xDEAD, 0x9F00: 0xAF00})
        self.assertNotIn(wm.WAIT, [s[0] for s in self.log])


if __name__ == "__main__":
    unittest.main()
