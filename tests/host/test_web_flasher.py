#!/usr/bin/env python3
"""Host tests for scripts/t3_web_flasher.py against a simulated meter.

The page's server and the scripts it runs are the real ones, in a temporary copy of scripts/. Only the USB
tools, the external packer and GitHub are replaced; the "meter" is a 2 MB file with a mode.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
"""
from __future__ import annotations

import hashlib
import http.client
import importlib.util
import json
import os
import pathlib
import shutil
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_uboot_scripts as base  # noqa: E402

STOCK = b"\x00T3_BLE\x00V2.0.4\x00".ljust(64, b"\x5a")
OPEN_T3 = b"ATORCH,T3,\x000.6.2-scpi\x00".ljust(96, b"\xa5")
OPEN_XT = b"ATORCH,XT369P,\x000.6.2-scpi\x00".ljust(96, b"\xa5")

SIM = '''
import json, os, pathlib, shutil, sys
ROOT = pathlib.Path({root!r})

def mode():
    return (ROOT / "mode").read_text()

def set_mode(new, product="ATORCH T3 V2.0.4"):
    (ROOT / "mode").write_text(new)
    dev = ROOT / "sys" / "1-1"
    shutil.rmtree(dev, ignore_errors=True)
    if new == "gone":
        return
    vid, pid = ("4c4a", "2942") if new == "uboot" else ("0483", "5750")
    sg = dev / "1-1:1.0" / "host1" / "target1" / "1:0:0:0" / "scsi_generic" / "sg7"
    (sg if new == "uboot" else dev).mkdir(parents=True)
    for name, text in dict(idVendor=vid, idProduct=pid, busnum="1", devnum="2",
                           manufacturer="IAP" if new == "bootloader" else "APP", product=product).items():
        (dev / name).write_text(text)
'''

PROBE = '''
import sys
sys.path.insert(0, {root!r})
import sim
if sim.mode() != "app":
    sys.exit(1)
if "--reboot" in sys.argv:
    sim.set_mode("uboot")
'''

DEVFIND = '''
import sys
sys.path.insert(0, {root!r})
import sim

def find_jl_devices():
    return [{{"name": "BR35 UBOOT1.00", "path": "sim"}}] if sim.mode() == "uboot" else []
'''

TOOL = '''
import cmd as cmdlib, sys, time, types
sys.path.insert(0, {root!r})
import sim
flash = sim.ROOT / "flash.bin"
fault = (sim.ROOT / "fault").read_text()

def swap():  # another meter in flash mode takes over
    flash.rename(sim.ROOT / "first.bin")
    (sim.ROOT / "other.bin").rename(flash)

while sim.mode() != "uboot":
    time.sleep(0.1)
for cmd in sys.argv[3:]:
    with (sim.ROOT / "commands").open("a") as f:
        f.write(cmd + "\\n")
    op, *args = cmd.split(maxsplit=3)
    if op == "reset":
        sim.set_mode("app")
        sys.exit(1)
    if op == "check_mac":  # the real check, added by t3_uboot_same_meter.py
        dev = types.SimpleNamespace(flash_read=lambda addr, size: flash.read_bytes()[addr:addr + size])
        cmdlib.Cmd.do_check_mac(types.SimpleNamespace(dev=dev, flash_io_max=512), args[0])
        continue
    addr = int(args[0], 0)
    if op == "read":
        print("\\rReading:  50%|", end="", file=sys.stderr)
        length = int(args[1], 0)
        if fault == "unplug":
            sim.set_mode("gone")
            time.sleep(60)
        open(args[2], "wb").write(flash.read_bytes()[addr:addr + length])
        print("\\rReading: 100%|", file=sys.stderr)
        if fault == "swap before write" and addr == 0x1FF000:
            swap()
    elif op == "write":
        print("Erasing: 100%|\\nWriting: 100%|", file=sys.stderr)
        data = bytearray(open(" ".join(args[1:]), "rb").read())
        if fault in ("corrupt", "swap"):
            data[-1] ^= 1
        raw = bytearray(flash.read_bytes())
        raw[addr:addr + len(data)] = data
        flash.write_bytes(raw)
        if fault == "swap":
            swap()
'''

PACKER = '''
import pathlib, shutil, sys
shutil.copy(pathlib.Path({root!r}) / "packed.bin", sys.argv[sys.argv.index("--out") + 1])
'''


def slot_of(app: bytes) -> bytes:
    return bytes(base._build_synthetic_2mb_backup(app_payload=app)[0x5000 : 0x5000 + 0x100 + len(app)])


class WebFlasherTest(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name) / "repo with space"
        shutil.copytree(base.SCRIPTS_DIR, self.root / "scripts", ignore=shutil.ignore_patterns("__pycache__"))
        for rel, text in {
            "sim.py": SIM, "scripts/t3_uboot_probe.py": PROBE,
            "third_party/jl-uboot-tool/jldevfind.py": DEVFIND,
            "third_party/jl-uboot-tool/jluboottool.py": TOOL,
            ".ref/Open-Atorch-T3/scripts/pack_t3_slot.py": PACKER,
        }.items():
            path = self.root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text.format(root=str(self.root)))
        (self.root / "fault").write_text("")
        (self.root / "commands").write_text("")
        for node in ("dev/bus/usb/001/002", "dev/sg7"):
            (self.root / node).parent.mkdir(parents=True, exist_ok=True)
            (self.root / node).touch()
        self.flash = self.root / "flash.bin"
        self.flash.write_bytes(base._build_synthetic_2mb_backup(app_payload=STOCK))
        (self.root / "packed.bin").write_bytes(slot_of(OPEN_T3))
        self.sim = self.load("sim", self.root / "sim.py")
        self.sim.set_mode("app")

        # Import the copy with its own sibling modules, so that REPO_ROOT is the temporary folder.
        siblings = ("t3_uboot_common", "patch_slot_header", "t3_model", "t3_restore_stock", "convert_template_v203")
        saved = {n: sys.modules.pop(n) for n in siblings if n in sys.modules}
        path = list(sys.path)
        sys.path.insert(0, str(self.root / "scripts"))
        try:
            self.web = self.load("t3_web_flasher", self.root / "scripts" / "t3_web_flasher.py")
        finally:
            sys.path[:] = path
            for name in siblings:
                sys.modules.pop(name, None)
            sys.modules.update(saved)
        self.assertEqual(self.web.REPO_ROOT, self.root)
        for name, value in {"SYSFS_USB": self.root / "sys", "DEV_DIR": self.root / "dev", "METER_GONE_SECONDS": 2}.items():
            self.enterContext(mock.patch.object(self.web, name, value))
        self.enterContext(mock.patch.dict(os.environ, {"ALLOW_UNPINNED_REF": "1"}))

        self.flasher = self.web.Flasher(self.root / "web-flasher", [self.root / "backups"])
        self.server = self.web.Server(0, self.flasher)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    @staticmethod
    def load(name: str, path: pathlib.Path):
        spec = importlib.util.spec_from_file_location(name, path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod

    def request(self, method: str, path: str, body: bytes = b"", **headers) -> tuple[int, bytes]:
        conn = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=30)
        try:
            conn.request(method, path, body, {"X-Key": self.server.key, **headers})
            res = conn.getresponse()
            return res.status, res.read()
        finally:
            conn.close()

    def post(self, action: str, body: bytes = b"") -> dict:
        """Do an action, wait for its job and return {"error": ...} or the finished job."""
        status, data = self.request("POST", "/api/" + action, body)
        if status != 200:
            return json.loads(data)
        for _ in range(600):
            state = self.state()
            if not state["job"] or state["job"]["status"] != "running":
                return state["job"] or {}
            time.sleep(0.05)
        self.fail("job did not finish")

    def flash_slot(self, model: str = "T3", digest: str | None = None) -> dict:
        digest = digest or self.state()["slot"]["sha256"]
        return self.post("flash", json.dumps({"model": model, "sha256": digest}).encode())

    def state(self) -> dict:
        return json.loads(self.request("GET", "/api/state")[1])

    def commands(self) -> str:
        return (self.root / "commands").read_text()

    def prepare(self) -> None:
        """Back up, choose firmware and combine."""
        self.assertEqual(self.post("backup")["status"], "done", self.state()["job"])
        self.assertNotIn("error", self.post("upload-firmware", OPEN_T3))
        self.assertEqual(self.post("combine")["status"], "done", self.state()["job"])

    def test_backup_combine_flash(self) -> None:
        before = self.flash.read_bytes()
        self.prepare()
        state = self.state()
        self.assertEqual(len(state["backups"]), 1)  # two identical dumps are one backup
        self.assertEqual((state["backups"][0]["model"], state["backups"][0]["stock"]), ("T3", True))
        self.assertEqual(self.request("GET", "/api/file/backup")[1], before)
        self.assertEqual(self.flash.read_bytes(), before)

        job = self.flash_slot()
        self.assertEqual(job["status"], "done", job)
        combined = self.request("GET", "/api/file/combined")[1]
        self.assertEqual(hashlib.sha256(combined).hexdigest(), state["slot"]["sha256"])
        after = self.flash.read_bytes()
        end = 0x5000 + len(combined)
        self.assertEqual(after[0x5000:end], combined)
        self.assertEqual((after[:0x5000], after[end:]), (before[:0x5000], before[end:]))
        self.assertEqual(self.sim.mode(), "app")

    def test_flash_needs_the_confirmed_model(self) -> None:
        self.prepare()
        for body in (b"", b"[]", b'{"model": "T3"}'):
            self.assertIn("error", self.post("flash", body))
        self.assertEqual(self.flash_slot("XT369P")["status"], "failed")
        self.assertNotIn("write", self.commands())

    def test_backup_of_another_meter_is_refused(self) -> None:
        self.prepare()
        other = bytes(base._build_synthetic_2mb_backup(mac6_le=b"\x09\x00\x00\x00\x00\x02", app_payload=STOCK))
        self.flash.write_bytes(other)
        for path in self.flasher.new_backups.glob("*.bin"):  # replacing the file must not change whose image it is
            path.write_bytes(other)
        job = self.flash_slot()
        self.assertEqual(job["status"], "failed")
        self.assertIn("different meter", job["message"])
        self.assertNotIn("write", self.commands())
        self.assertEqual(self.sim.mode(), "app")

    def test_other_meter_during_a_retry_is_refused(self) -> None:
        self.prepare()
        other = bytes(base._build_synthetic_2mb_backup(mac6_le=b"\x09\x00\x00\x00\x00\x02", app_payload=STOCK))
        (self.root / "other.bin").write_bytes(other)
        (self.root / "fault").write_text("swap")
        job = self.flash_slot()
        self.assertEqual(job["status"], "failed")
        self.assertIn("Another meter was connected", job["message"])
        self.assertEqual(self.flash.read_bytes(), other)
        self.assertEqual(self.commands().count("write"), 1)

    def test_other_meter_before_the_first_write_is_refused(self) -> None:
        self.prepare()
        first = self.flash.read_bytes()
        other = bytes(base._build_synthetic_2mb_backup(mac6_le=b"\x09\x00\x00\x00\x00\x02", app_payload=STOCK))
        (self.root / "other.bin").write_bytes(other)
        (self.root / "fault").write_text("swap before write")
        job = self.flash_slot()
        self.assertEqual(job["status"], "failed")
        self.assertIn("before writing", job["message"])
        self.assertEqual((self.flash.read_bytes(), (self.root / "first.bin").read_bytes()), (other, first))
        self.assertIn("check_mac", self.commands())
        self.assertNotIn("write", self.commands())

    def test_image_changed_after_confirming_is_refused(self) -> None:
        self.prepare()
        confirmed = self.state()["slot"]["sha256"]
        app = OPEN_T3[:-1] + b"\xa6"
        (self.root / "packed.bin").write_bytes(slot_of(app))
        self.assertNotIn("error", self.post("upload-firmware", app))  # as from a second tab
        self.assertEqual(self.post("combine")["status"], "done")
        self.assertIn("changed after you confirmed", self.flash_slot(digest=confirmed)["message"])
        self.assertNotIn("write", self.commands())
        self.assertEqual(self.flash_slot()["status"], "done")

    def test_only_one_action_at_a_time(self) -> None:
        self.prepare()
        entered, leave = threading.Event(), threading.Event()
        select = self.flasher.select_backup

        def slow_select(backup_id: str) -> None:
            entered.set()
            leave.wait(10)
            select(backup_id)

        backup = self.state()["backup"].encode()
        with mock.patch.object(self.flasher, "select_backup", slow_select):
            first = threading.Thread(target=self.request, args=("POST", "/api/select", backup))
            first.start()
            self.assertTrue(entered.wait(10))
            for action, body in (("combine", b""), ("upload-firmware", OPEN_T3), ("select", backup)):
                status, data = self.request("POST", "/api/" + action, body)
                self.assertEqual(status, 409)
                self.assertIn("still running", json.loads(data)["error"])
            leave.set()
            first.join(10)
        self.assertEqual(self.request("POST", "/api/nope")[0], 404)
        self.assertEqual(self.flash_slot()["status"], "done")

    def test_usb_name_of_another_model_is_refused(self) -> None:
        self.prepare()
        self.sim.set_mode("app", "ATORCH D5P V2.0.3")
        self.assertIn("D5P", self.flash_slot()["message"])
        self.assertEqual(self.sim.mode(), "app")

    def test_failed_readback_keeps_flash_mode_and_can_be_retried(self) -> None:
        self.prepare()
        (self.root / "fault").write_text("corrupt")
        job = self.flash_slot()
        self.assertEqual((job["status"], self.sim.mode()), ("failed", "uboot"))
        self.assertIn("Keep the meter connected", job["message"])
        (self.root / "fault").write_text("")
        self.assertEqual(self.flash_slot()["status"], "done")

    def test_unplugged_meter_ends_the_job(self) -> None:
        (self.root / "fault").write_text("unplug")
        job = self.post("backup")
        self.assertEqual(job["status"], "failed")
        self.assertIn("disappeared", job["message"])

    def test_wrong_files_are_refused(self) -> None:
        self.assertIn("error", self.post("upload-backup", b"\xff" * 0x200000))
        self.assertIn("error", self.post("upload-firmware", OPEN_T3))  # no backup yet
        self.assertNotIn("error", self.post("upload-backup", self.flash.read_bytes()))
        for app in (OPEN_XT, STOCK, b"hello"):
            self.assertIn("error", self.post("upload-firmware", app))
        self.assertIn("error", self.post("select", b"nope"))
        self.assertNotIn("error", self.post("upload-backup", bytes(base._build_synthetic_2mb_backup(app_payload=OPEN_T3))))
        self.assertIn("stock firmware", self.post("upload-firmware", OPEN_T3)["error"])

    def test_bootloader_and_missing_meter_are_refused(self) -> None:
        for mode, text in (("bootloader", "without holding the buttons"), ("gone", "No meter found")):
            self.sim.set_mode(mode)
            self.assertIn(text, self.post("backup")["message"])

    def test_requests_need_key_and_local_host(self) -> None:
        self.assertEqual(self.request("GET", "/api/state", **{"X-Key": "wrong"})[0], 403)
        self.assertEqual(self.request("POST", "/api/backup", Host="evil.example")[0], 403)
        self.assertNotIn(self.server.key.encode(), self.request("GET", "/")[1])

    def test_release_download(self) -> None:
        self.assertNotIn("error", self.post("upload-backup", self.flash.read_bytes()))
        name = "ate-atorch-t3-open-v0.6.2-app.bin"
        url = self.web.RELEASE_DOWNLOADS + "v0.6.2/"
        release = {"tag_name": "v0.6.2", "published_at": "2026-12-30T00:00:00Z",
                   "assets": [{"name": n, "browser_download_url": url + n} for n in (name, "SHA256SUMS")]}
        files = {self.web.RELEASE_API: json.dumps(release).encode(), url + name: OPEN_T3,
                 url + "SHA256SUMS": f"{hashlib.sha256(OPEN_T3).hexdigest()}  {name}\n".encode()}
        with mock.patch.object(self.web, "http_get", lambda u, limit: files[u]):
            self.assertEqual(self.post("download")["status"], "done")
            self.assertEqual(self.state()["firmware"]["version"], "0.6.2-scpi")
            with self.assertRaisesRegex(self.web.FlasherError, "no image for the XT369P"):
                self.web.fetch_release("XT369P")
            files[url + name] = OPEN_T3 + b"\x00"
            self.assertIn("checksum", self.post("download")["message"])


if __name__ == "__main__":
    unittest.main()
