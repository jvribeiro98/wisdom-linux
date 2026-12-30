#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check how target/bin keeps and shows text messages. All numbers are made up."""
import errno
import importlib.machinery
import importlib.util
import json
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
BIN = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../target/bin")


def load(name, path):
    loader = importlib.machinery.SourceFileLoader(name, os.path.join(BIN, path))
    module = importlib.util.module_from_spec(importlib.util.spec_from_loader(name, loader))
    loader.exec_module(module)
    return module


md, sms = load("wisdom_modemd", "wisdom-modemd"), load("wisdom_sms", "wisdom-sms")
TEXT = sms.TEXT["en"]
CENTRE = bytes.fromhex("07911326040000f0")
STAMP = bytes.fromhex("62215212345480")   


def pack(codes, skip=0):
    n = sum(c << 7 * (i + skip) for i, c in enumerate(codes))
    return n.to_bytes(((len(codes) + skip) * 7 + 7) // 8, "little")


def pdu(coding, length, data, header=b"", sender=bytes.fromhex("0b911346610089f6"), pid=0):
    return (CENTRE + bytes([0x44 if header else 0x04]) + sender + bytes([pid, coding])
            + STAMP + bytes([length]) + header + data)


def gsm(text, header=b"", **more):
    codes = []
    for c in text:
        if c in sms.GSM:
            codes.append(sms.GSM.index(c))
        else:
            codes += [0x1B, next(k for k, v in sms.SHIFT.items() if v == c)]
    skip = (len(header) * 8 + 6) // 7
    data = pack(codes, skip)[len(header):]
    return pdu(0, len(codes) + skip, data, header, **more)


def lines(*raw):
    return [json.dumps({"received": 1000 + i, "pdu": r.hex()}) for i, r in enumerate(raw)]


def texts(*raw):
    return [m[2] for m in sms.messages(lines(*raw), TEXT)]


class Decode(unittest.TestCase):
    def test_known_message(self):
        # a widely used example of a received message
        m = sms.decode(bytes.fromhex("07911326040000F0040B911346610089F60000208062917314080C"
                                     "C8F71D14969741F977FD07"))
        self.assertEqual((m["sender"], m["text"], m["part"]), ("+31641600986", "How are you?", None))
        self.assertEqual(m["sent"], 1030390661)

    def test_alphabets(self):
        self.assertEqual((len(sms.GSM), sms.GSM[0x41], sms.GSM[0x7F]), (128, "A", "à"))
        self.assertEqual(texts(gsm("Còdigo [1] {2} €5, até jà à noite")), ["Còdigo [1] {2} €5, até jà à noite"])
        t = "Olá, João! ção 👍".encode("utf-16-be")
        self.assertEqual(texts(pdu(8, len(t), t)), ["Olá, João! ção 👍"])
        header = bytes.fromhex("03240103")       # the Portuguese extension
        codes = [0x6E, 0x1B, 0x7B, 0x6F]
        self.assertEqual(texts(pdu(0, 9, pack(codes, 5)[4:], header)), ["não"])
        self.assertEqual([sms.alphabet(c) for c in (0, 0x11, 4, 8, 0x18, 0xC8, 0xE0, 0xF0, 0xF5)],
                         ["gsm", "gsm", "data", "ucs2", "ucs2", "gsm", "ucs2", "gsm", "data"])

    def test_sender_names_and_short_numbers(self):
        name = pack([sms.GSM.index(c) for c in "Banco X"])
        self.assertEqual(sms.decode(gsm("x", sender=bytes([13, 0xD0]) + name))["sender"], "Banco X")
        self.assertEqual(sms.decode(gsm("x", sender=bytes.fromhex("05a12143f5")))["sender"], "12345")

    def test_time(self):
        self.assertEqual(sms.timestamp(bytes.fromhex("62215212345421")), 1798235025 - 3 * 3600)
        self.assertEqual(sms.timestamp(bytes.fromhex("62215212345429")), 1798235025 + 3 * 3600)
        self.assertIsNone(sms.timestamp(bytes(7)))

    def test_long_messages(self):
        part = lambda n, t: gsm(t, bytes([5, 0, 3, 7, 3, n]))
        self.assertEqual(texts(part(2, "two "), part(1, "one "), part(3, "three")), ["one two three"])
        self.assertEqual(texts(part(1, "one"), part(3, "three")), [f"one {TEXT['part']} three"])
        self.assertEqual(texts(part(2, "two")), [f"{TEXT['part']} two {TEXT['part']}"])
        # the same reference again is another message
        self.assertEqual(len(texts(*(part(n, "a") for n in (1, 2, 3, 1)))), 2)
        # an emoji split between two parts
        whole = "a👍b".encode("utf-16-be")
        halves = [pdu(8, 6 + len(d), d, bytes([5, 0, 3, 9, 2, n]))
                  for n, d in ((1, whole[:4]), (2, whole[4:]))]
        self.assertEqual(texts(*halves), ["a👍b"])
        self.assertEqual(texts(gsm("x", bytes([6, 8, 4, 1, 2, 1, 1]))), ["x"])

    def test_what_is_not_text(self):
        push = pdu(4, 10, b"\x01\x02\x03", bytes.fromhex("0605040b8423f0"))
        self.assertEqual(texts(push), [TEXT["data"]])
        self.assertEqual(texts(gsm("silent", pid=0x40)), [])
        self.assertEqual(texts(gsm("cut")[:-2]), [TEXT["bad"]])
        for n in range(30):
            sms.messages(lines(gsm("anything")[:n]), TEXT)      # never stops the window
        self.assertEqual(sms.messages(["", "{", "[]", '{"pdu": "zz"}'] + lines(gsm("ok")), TEXT)[0][2], "ok")

    def test_order(self):
        self.assertEqual(texts(gsm("first"), gsm("second")), ["second", "first"])


class Receive(unittest.TestCase):
    def setUp(self):
        self.lines, self.sent = [], []
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.modem = md.Modem(1, 2, bytearray(16), self.lines.append)
        self.modem.messages = md.Messages(folder.name)
        self.path = os.path.join(folder.name, "messages.jsonl")
        patch = mock.patch.object(md.os, "write", lambda fd, d: self.sent.append(d))
        patch.start()
        self.addCleanup(patch.stop)

    def arrives(self, raw, number=9):
        self.sent.clear()
        body = struct.pack("<2BH2B", 2, 1, 0xFFFF, number, len(raw)) + raw
        self.modem.on_ipc(md.frame(235, struct.pack("<H5B", len(body) + 7, 1, 0, 4, 2, 3) + body))
        return [d[4:] for d in self.sent]

    def stored(self):
        with open(self.path, encoding="ascii") as f:
            return f.readlines()

    def test_kept_then_confirmed(self):
        raw = gsm("a secret")
        with mock.patch.object(md.os, "fsync") as sync:
            answer, = self.arrives(raw)
            sync.assert_called_once()
        # 12 bytes, group 4, index 6, execute, GSM, no error, number of the message
        self.assertEqual((answer[:2], answer[4:]), (b"\x0c\0", bytes.fromhex("040601 02 0000 09 00")))
        self.assertEqual(sms.messages(self.stored(), TEXT)[0][2], "a secret")
        self.assertEqual(self.lines, ["text message kept"])     # nothing of it in the log

    def test_repeated(self):
        self.arrives(gsm("one"))
        self.assertEqual(self.arrives(gsm("one"), 10)[0][4:], bytes.fromhex("040601 02 0000 0a 00"))
        self.arrives(gsm("two"))
        self.assertEqual(len(self.stored()), 2)

    def test_not_kept_not_confirmed(self):
        self.arrives(gsm("one"))
        with mock.patch.object(md.os, "fsync", side_effect=OSError(errno.ENOSPC, "no room")):
            self.assertEqual(self.arrives(gsm("two"))[0][4:], bytes.fromhex("040601 02 8080 09 00"))
        self.assertEqual(len(self.stored()), 1)
        self.arrives(gsm("two"))                                # the network tries again
        self.assertEqual(len(self.stored()), 2)

    def test_after_a_power_failure(self):
        with open(self.path, "w", encoding="ascii") as f:
            f.write('{"received": 1, "pd')
        self.arrives(gsm("next"))
        self.assertEqual([m[2] for m in sms.messages(self.stored(), TEXT)], ["next"])

    def test_without_a_folder_nothing_is_confirmed(self):
        self.modem.messages = None
        self.assertEqual(self.arrives(gsm("x")), [])

    def test_says_that_it_takes_messages(self):
        sim = md.frame(235, bytes.fromhex("0900010005010382 00"))
        self.modem.on_ipc(sim)
        self.modem.on_ipc(sim)
        ready = [b"\x04\x07\x03", b"\x04\x0c\x03\x01"]
        self.assertEqual([d[8:] for d in self.sent], ready)
        # its answer is the same message, which must not be answered in turn
        self.modem.on_ipc(md.frame(235, bytes.fromhex("0800020004070302")))
        self.assertEqual([d[8:] for d in self.sent], ready)
        # it starts anew once the SIM is read
        self.modem.on_ipc(md.frame(235, bytes.fromhex("0900010005010383 00")))
        self.assertEqual([d[8:] for d in self.sent], ready * 2)


if __name__ == "__main__":
    unittest.main()
