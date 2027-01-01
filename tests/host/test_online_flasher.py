#!/usr/bin/env python3
"""Host tests for web/online-flasher.html: image building and the two-button bootloader protocol.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import pathlib
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_uboot_scripts as base  # noqa: E402

PAGE = base.REPO_ROOT / "web" / "online-flasher.html"
NODE = shutil.which("node")
psh = base.patch_slot_header


def payload(head: bytes, size: int, seed: int) -> bytes:
    return (head + random.Random(seed).randbytes(size))[:size]


def backup(app: bytes, resources: bytes, vm: tuple[int, int] = (0x138000, 0xBA000)) -> bytes:
    """A stock backup with resources after app.bin, in the V2.0.4 or an older layout."""
    img = base._build_synthetic_2mb_backup(app_payload=app)
    end = 0x100 + len(app) + len(resources)
    plain = psh.transform_slot_prefix(img[0x5000 : 0x5000 + 0x133000], 0x133000)
    plain[0x100 + len(app) : end] = resources
    plain[end:] = b"\xff" * (len(plain) - end)
    base.convert_v203._set_addr_len(plain, 2, *vm)
    base.convert_v203._set_addr_len(plain, 3, 0, vm[0])
    struct.pack_into("<H", plain, 2, psh.crc16_xmodem(plain[0x20 : 0x100 + len(app)]))
    struct.pack_into("<H", plain, 0, psh.crc16_xmodem(plain[2:32]))
    img[0x5000:0x138000] = psh.transform_slot_prefix(plain, len(plain))
    if vm[0] != 0x138000:  # there the rest is unwritten flash, then the settings
        img[0x5000 + end : vm[0]] = b"\xff" * (vm[0] - 0x5000 - end)
        img[vm[0] : 0x138000] = b"\x37" * (0x138000 - vm[0])
    return bytes(img)


@unittest.skipUnless(NODE, "node is not installed")
class OnlineFlasherTest(unittest.TestCase):
    RES = payload(b"\x11", 0x1400, 1)
    STOCK = {"T3": payload(b"\x00T3_BLE\x00V2.0.3\x00", 0x4000, 2), "XT369P": payload(b"\x00XT369P_BLE\x00", 0x4000, 3)}

    def flash(self, raw: bytes, app: bytes, scenario: str = "ok") -> tuple[bytes, bytes] | str:
        with tempfile.TemporaryDirectory() as td:
            paths = [pathlib.Path(td) / n for n in ("backup.bin", "app.bin", "out.bin")]
            paths[0].write_bytes(raw)
            paths[1].write_bytes(app)
            res = subprocess.run([NODE, str(HERE / "online_flasher_sim.js"), str(PAGE), *map(str, paths), scenario],
                                 capture_output=True, text=True, timeout=60)
            if res.returncode:
                return res.stdout + res.stderr
            return paths[2].read_bytes(), pathlib.Path(str(paths[2]) + ".slot").read_bytes()

    def check(self, raw: bytes, app: bytes, scenario: str = "ok") -> None:
        result = self.flash(raw, app, scenario)
        self.assertIsInstance(result, tuple, result)
        flash, slot = result
        plain = psh.transform_slot_prefix(slot, len(slot))
        self.assertEqual(psh.verify_plain_header_and_app(plain)[3], psh.DEFAULT_VM_SIZE)
        self.assertEqual(plain[0x100 : 0x100 + len(app) + len(self.RES)], app + self.RES)
        end = 0x5000 + len(slot)
        self.assertEqual(flash[0x5000:end], slot)
        self.assertEqual(flash[end : end + 0x1000], b"\xff" * 0x1000)
        self.assertEqual((flash[:0x5000], flash[end + 0x1000 :]), (raw[:0x5000], raw[end + 0x1000 :]))

    def test_layouts_and_sizes(self) -> None:
        for model, vm in (("T3", (0x138000, 0xBA000)), ("T3", (0x133000, 0xBF000)), ("XT369P", (0x136000, 0xBC000))):
            raw = backup(self.STOCK[model], self.RES, vm)
            for size in (0x9000, 0xA320, 0xBC20):  # the number of chunks is odd and even
                with self.subTest(model=model, vm=hex(vm[0]), size=size):
                    self.check(raw, payload(f"ATORCH,{model},\x000.6.2-scpi\x00".encode(), size, size))

    def test_transfer_faults_are_noticed_and_can_be_repeated(self) -> None:
        raw = backup(self.STOCK["T3"], self.RES)
        for scenario in ("corrupt", "drop"):
            with self.subTest(scenario=scenario):
                self.check(raw, payload(b"ATORCH,T3,\x000.6.2-scpi\x00", 0x9000, 4), scenario)

    def test_confirmation_and_transfer_are_tied_to_the_selection(self) -> None:
        res = subprocess.run([NODE, str(HERE / "online_flasher_ui.js"), str(PAGE)], capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_wrong_files_are_refused(self) -> None:
        raw, app = backup(self.STOCK["T3"], self.RES), payload(b"ATORCH,T3,", 0x9000, 5)
        damaged = bytearray(raw)
        damaged[0x6000] ^= 1
        big = payload(b"ATORCH,T3,", 0x131000, 6)
        for text, args in {
            "is for the XT369P": (raw, payload(b"ATORCH,XT369P,", 0x9000, 5)),
            "exactly 2 MB": (raw[:-1], app), "checksum is wrong": (bytes(damaged), app),
            "not an app.bin": (raw, self.STOCK["T3"]), "too large": (raw, big),
            "made with the open firmware": (backup(app, self.RES), app),
        }.items():
            with self.subTest(text):
                self.assertIn(text, self.flash(*args))


if __name__ == "__main__":
    unittest.main()
