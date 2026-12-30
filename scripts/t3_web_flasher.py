#!/usr/bin/env python3
"""Local web page to back up, combine and flash an ATORCH T3 or XT369P.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Browsers block USB mass storage devices, and the meter's BR35UBOOT1.00 flash mode is one, so the page
cannot reach the meter by itself. This server (standard library only, 127.0.0.1 only) does the work by
running the existing scripts: t3_backup.py, convert_template_v203.py, pack_slot.sh and t3_flash_slot.py.

Usage: .venv/bin/python scripts/t3_web_flasher.py
"""
from __future__ import annotations

import argparse
import datetime as dt
import glob
import hashlib
import http.server
import importlib.util
import json
import os
import pathlib
import re
import secrets
import signal
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import webbrowser

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from convert_template_v203 import convert_template  # noqa: E402
from patch_slot_header import VM_EXPECTED_ADDR  # noqa: E402
from t3_model import detect_app_model, detect_usb_model, unscramble_slot  # noqa: E402
from t3_restore_stock import validate_backup_bytes  # noqa: E402
from t3_uboot_common import (  # noqa: E402
    APP_SLOT_MAX_SIZE,
    APP_SLOT_OFFSET,
    DEFAULT_FLASH_SIZE,
    REPO_ROOT,
    T3_PIDS,
    T3_VID,
    TOOL_DIR,
    sha256_file,
)

PAGE = SCRIPT_DIR / "t3_web_flasher.html"
SYSFS_USB = pathlib.Path("/sys/bus/usb/devices")
DEV_DIR = pathlib.Path("/dev")
UBOOT_ID = (0x4C4A, 0x2942)
RELEASE_REPO = "ksstech/ate-atorch-t3-open"
RELEASE_API = f"https://api.github.com/repos/{RELEASE_REPO}/releases/latest"
RELEASE_DOWNLOADS = f"https://github.com/{RELEASE_REPO}/releases/download/"
METER_GONE_SECONDS = 60  # longer than the 25 s the scripts wait for a mode change
PYTHON_MODULES = {"usb": "pyusb", "yaml": "pyyaml", "crcmod": "crcmod", "tqdm": "tqdm", "Cryptodome": "pycryptodomex"}
OPEN_VERSION = rb"\d+\.\d+\.\d+[a-z0-9.-]{0,16}-scpi"
PROGRESS = re.compile(r"(Reading|Erasing|Writing):\s+(\d+)%")


class FlasherError(Exception):
    """A problem to show to the person using the page."""


# --- meter and setup ---------------------------------------------------------------------------


def _read(path: pathlib.Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return ""


def find_meters() -> list[dict]:
    """List connected meters from sysfs, without opening or disturbing them."""
    meters = []
    for dev in sorted(SYSFS_USB.glob("*")):
        try:
            usb_id = int(_read(dev / "idVendor"), 16), int(_read(dev / "idProduct"), 16)
        except ValueError:
            continue
        maker, product = _read(dev / "manufacturer"), _read(dev / "product")
        if usb_id == UBOOT_ID:
            mode = "uboot"
            nodes = [str(DEV_DIR / pathlib.Path(p).name)
                     for p in glob.glob(f"{glob.escape(str(dev))}/*/host*/target*/*/scsi_generic/sg*")]
        elif usb_id[0] == T3_VID and usb_id[1] in T3_PIDS:
            mode = "bootloader" if maker == "IAP" or "V1.0.1" in product else "app"
            try:
                nodes = [str(DEV_DIR / f"bus/usb/{int(_read(dev / 'busnum')):03d}/{int(_read(dev / 'devnum')):03d}")]
            except ValueError:
                nodes = []
        else:
            continue
        meters.append({
            "mode": mode,
            "product": product,
            "model": detect_usb_model(product) if mode == "app" else None,
            "node": nodes[0] if nodes else None,
            "access": any(os.access(n, os.R_OK | os.W_OK) for n in nodes),
        })
    return meters


def setup_problems() -> list[str]:
    problems = []
    missing = [pip for mod, pip in PYTHON_MODULES.items() if importlib.util.find_spec(mod) is None]
    if missing:
        problems.append(f"Python packages are missing ({', '.join(missing)}). Start this with .venv/bin/python, "
                        "set up as in docs/INSTALL.md §2.")
    if not (TOOL_DIR / "jluboottool.py").exists():
        problems.append("The flash tool is missing. Run: git submodule update --init third_party/jl-uboot-tool")
    if not (REPO_ROOT / ".ref" / "Open-Atorch-T3" / "scripts" / "pack_t3_slot.py").exists():
        problems.append("The packer is missing. Set up .ref/Open-Atorch-T3 as in docs/INSTALL.md §6a, step 2.")
    return problems


# --- images ------------------------------------------------------------------------------------


def inspect_backup(raw: bytes, label: str) -> dict:
    """Validate a full backup and describe it. Raises ValueError if it is damaged or not from a meter."""
    info = validate_backup_bytes(raw, label=label)
    plain = unscramble_slot(raw[APP_SLOT_OFFSET : APP_SLOT_OFFSET + APP_SLOT_MAX_SIZE])
    model = detect_app_model(plain)
    if model is None:
        raise ValueError(f"{label}: cannot tell whether this is from a T3 or an XT369P")
    stock = f"ATORCH,{model},".encode() not in plain
    version = re.search(rb"V\d\.\d\.\d+" if stock else OPEN_VERSION, plain)
    return {
        "model": model,
        "stock": stock,
        "version": version.group().decode() if version else "",
        "vm": struct.unpack_from("<I", plain, 64 + 4)[0],
        "mac": info.mac_colon_msb,
        "sha256": info.full_sha256,
    }


def make_template(raw: bytes) -> tuple[bytes, bool]:
    """Cut the packing template from a full backup. Returns (template, layout was converted)."""
    template = raw[: APP_SLOT_OFFSET + APP_SLOT_MAX_SIZE]
    head = unscramble_slot(template[APP_SLOT_OFFSET : APP_SLOT_OFFSET + 0x100])
    if struct.unpack_from("<I", head, 64 + 4)[0] == VM_EXPECTED_ADDR:
        return template, False
    return convert_template(template)[0], True


def describe_app(app: bytes) -> dict:
    model = detect_app_model(app)
    if model is None or f"ATORCH,{model},".encode() not in app:
        raise FlasherError("This is not an app.bin of this firmware for a T3 or XT369P.")
    version = re.search(OPEN_VERSION, app)
    return {"model": model, "version": version.group().decode() if version else "", "size": len(app)}


# --- release download --------------------------------------------------------------------------


def http_get(url: str, limit: int) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "t3-web-flasher"})
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            data = resp.read(limit + 1)
    except urllib.error.HTTPError as exc:
        hint = " GitHub limits how often you can ask; try again in an hour." if exc.code in (403, 429) else ""
        raise FlasherError(f"GitHub answered with error {exc.code}.{hint}") from exc
    except OSError as exc:
        raise FlasherError(f"Could not reach GitHub: {exc}") from exc
    if len(data) > limit:
        raise FlasherError("The download is larger than expected.")
    return data


def fetch_release(model: str) -> tuple[bytes, dict]:
    """Download the latest release image for a model and check it against SHA256SUMS."""
    try:
        release = json.loads(http_get(RELEASE_API, 4 << 20))
        tag, assets = release["tag_name"], {a["name"]: a["browser_download_url"] for a in release["assets"]}
    except (ValueError, KeyError, TypeError) as exc:
        raise FlasherError("GitHub sent an answer this page does not understand.") from exc
    name = f"ate-atorch-t3-open-{tag}{'' if model == 'T3' else '-' + model.lower()}-app.bin"
    if name not in assets:
        raise FlasherError(f"Release {tag} has no image for the {model}.")
    if "SHA256SUMS" not in assets:
        raise FlasherError(f"Release {tag} has no checksums, so the download cannot be checked.")
    if not all(assets[n].startswith(RELEASE_DOWNLOADS) for n in (name, "SHA256SUMS")):
        raise FlasherError("The release points to an unexpected download address.")
    sums = dict(reversed(line.split(maxsplit=1)) for line in
                http_get(assets["SHA256SUMS"], 1 << 16).decode("ascii", "replace").splitlines() if len(line.split()) == 2)
    app = http_get(assets[name], APP_SLOT_MAX_SIZE)
    if hashlib.sha256(app).hexdigest() != sums.get(name):
        raise FlasherError("The downloaded image does not match its published checksum. Try again.")
    return app, {"name": name, "source": f"Release {tag}, checksum OK", "published": release.get("published_at") or ""}


# --- application state -------------------------------------------------------------------------


class Flasher:
    def __init__(self, work_dir: pathlib.Path, backup_dirs: list[pathlib.Path]) -> None:
        self.work = work_dir
        self.new_backups = work_dir / "backups"
        self.backup_dirs = [self.new_backups, *backup_dirs]
        for d in (self.work, self.new_backups):
            d.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.lock = threading.RLock()
        self.op = threading.Lock()  # held by the one action or job that may change something
        self.cache: dict[tuple, dict | None] = {}
        self.backups: dict[str, dict] = {}
        self.backup: str | None = None
        self.firmware: dict | None = None
        self.slot: dict | None = None
        self.job: dict | None = None
        self.setup = setup_problems()

    # backups

    def scan_backups(self) -> None:
        """Find valid full backups. The files are only read; exact copies are listed once."""
        found: dict[str, dict] = {}
        for path in sorted({p.resolve() for d in self.backup_dirs if d.is_dir() for p in d.glob("*.bin")}):
            try:
                st = path.stat()
                if st.st_size != DEFAULT_FLASH_SIZE:
                    continue
                key = (str(path), st.st_mtime_ns)
                if key not in self.cache:
                    try:
                        self.cache[key] = inspect_backup(path.read_bytes(), path.name)
                    except ValueError:
                        self.cache[key] = None
            except OSError:
                continue
            info = self.cache[key]
            if info and info["sha256"] not in found:
                found[info["sha256"]] = {**info, "id": info["sha256"], "name": path.name, "path": str(path),
                                         "time": st.st_mtime}
        with self.lock:
            self.backups = found
            if self.backup not in found:
                self.backup = None

    def select_backup(self, backup_id: str) -> None:
        with self.lock:
            if backup_id not in self.backups:
                raise FlasherError("That backup is no longer there.")
            if backup_id != self.backup:
                self.backup, self.slot = backup_id, None
                if self.firmware and self.firmware["model"] != self.backups[backup_id]["model"]:
                    self.firmware = None

    def current_backup(self) -> dict:
        if self.backup is None:
            raise FlasherError("Choose or make a backup first.")
        return self.backups[self.backup]

    def stock_backup(self) -> dict:
        """The chosen backup, if it can be combined. After an open firmware slot, old flash contents follow,
        so where the vendor's resources end is not known there."""
        backup = self.current_backup()
        if not backup["stock"]:
            raise FlasherError("This backup was made with the open firmware. Choose the one made with stock firmware.")
        return backup

    def upload_backup(self, raw: bytes) -> None:
        try:
            inspect_backup(raw, "This file")
        except ValueError as exc:
            raise FlasherError(f"Not a usable full backup. {exc}") from exc
        digest = hashlib.sha256(raw).hexdigest()
        path = self.new_backups / f"imported_{digest[:12]}.bin"
        if not path.exists():
            path.write_bytes(raw)
        self.scan_backups()
        self.select_backup(digest)

    # firmware

    def set_firmware(self, app: bytes, meta: dict) -> None:
        info = describe_app(app)
        backup = self.stock_backup()
        if info["model"] != backup["model"]:
            raise FlasherError(f"This image is for the {info['model']}, but the backup is from a {backup['model']}.")
        (self.work / "app.bin").write_bytes(app)
        with self.lock:
            self.firmware, self.slot = {**info, **meta, "sha256": hashlib.sha256(app).hexdigest()}, None

    # jobs

    def begin(self) -> None:
        """Reserve the flasher for one action. Several browser tabs can send actions at the same time."""
        if not self.op.acquire(blocking=False):
            raise FlasherError("Something is still running. Wait until it has finished.")

    def start(self, kind: str, target) -> None:
        """Run target in the background. Call begin() first; the job releases the reservation."""
        with self.lock:
            self.job = {"kind": kind, "status": "running", "label": "Starting", "percent": None,
                        "log": [], "message": "", "touched": False, "wrote": False}
        threading.Thread(target=self._run_job, args=(target,), daemon=True).start()

    def _run_job(self, target) -> None:
        job = self.job
        try:
            message, status = target(), "done"
        except FlasherError as exc:
            message, status = str(exc), "failed"
        except Exception as exc:  # never leave the page waiting for a job that has died
            message, status = f"Unexpected error: {exc}", "failed"
        with self.lock:
            self.op.release()
            job.update(message=message, status=status, percent=None)

    def busy(self) -> bool:
        return self.op.locked()

    def label(self, text: str) -> None:
        self.job.update(label=text, percent=None)

    def run(self, cmd: list[str], env: dict | None = None, watch_meter: bool = True) -> int:
        """Run a script, collecting its log and progress. Returns the exit code."""
        proc = subprocess.Popen(
            cmd, cwd=REPO_ROOT, env={**os.environ, "PYTHONUNBUFFERED": "1", **(env or {})},
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            start_new_session=True,  # Ctrl+C in the terminal must not interrupt a write
        )
        gone = threading.Event()
        if watch_meter:
            threading.Thread(target=self._watch_meter, args=(proc, gone), daemon=True).start()
        pending = b""
        while chunk := os.read(proc.stdout.fileno(), 4096):
            *lines, pending = re.split(rb"[\r\n]", pending + chunk)
            for line in lines:
                self._output(line.decode("utf-8", "replace").rstrip())
        self._output(pending.decode("utf-8", "replace").rstrip())
        proc.stdout.close()
        rc = proc.wait()
        if gone.is_set():
            raise FlasherError("The meter disappeared from USB. Check the cable, reconnect it and try again.")
        return rc

    def _watch_meter(self, proc: subprocess.Popen, gone: threading.Event) -> None:
        # The flash tool waits forever for a meter that was unplugged, so stop it once nothing is there.
        last_seen = time.monotonic()
        while proc.poll() is None:
            if find_meters():
                last_seen = time.monotonic()
            elif time.monotonic() - last_seen > METER_GONE_SECONDS:
                gone.set()
                os.killpg(proc.pid, signal.SIGKILL)
                return
            time.sleep(1)

    def _output(self, line: str) -> None:
        if not line:
            return
        job = self.job
        if m := PROGRESS.search(line):
            step = m.group(1)
            job["touched"] |= step != "Reading"
            job["wrote"] |= step == "Writing"
            if job["kind"] == "flash":
                label = {"Reading": "Checking what was written" if job["wrote"] else "Checking the meter",
                         "Erasing": "Erasing the old firmware", "Writing": "Writing the new firmware"}[step]
            else:
                label = "Reading the meter"
            job.update(label=label, percent=int(m.group(2)))
            if m.group(2) != "100":
                return
        with self.lock:
            job["log"].append(line)

    @staticmethod
    def one_meter() -> dict:
        meters = find_meters()
        if not meters:
            raise FlasherError("No meter found. Connect the side [HID] port with a data cable.")
        if len(meters) > 1:
            raise FlasherError("More than one meter is connected. Leave only the one you want to use.")
        if meters[0]["mode"] == "bootloader":
            raise FlasherError("The meter is in its update bootloader. Unplug it and connect it again "
                               "without holding the buttons.")
        if not meters[0]["access"]:
            raise FlasherError("No permission to use the meter. Install the udev rules from docs/INSTALL.md §2 "
                               "and, in flash mode, run: sudo modprobe sg")
        return meters[0]

    def do_backup(self) -> str:
        self.one_meter()
        before = {p.name for p in self.new_backups.glob("*.bin")}
        self.label("Switching the meter to flash mode")
        rc = self.run([sys.executable, str(SCRIPT_DIR / "t3_backup.py"), "--count", "2",
                       "--out-dir", str(self.new_backups)])
        if rc != 0:
            for p in self.new_backups.glob("*.bin"):  # an unverified dump must not look like a backup
                if p.name not in before:
                    p.rename(p.with_suffix(".failed"))
            raise FlasherError("The backup failed. Nothing was changed on the meter. See the log.")
        self.scan_backups()
        for p in sorted(self.new_backups.glob("*.bin")):
            if p.name not in before:
                digest = sha256_file(p)
                if digest not in self.backups:
                    raise FlasherError("Both reads match, but the backup did not pass the checks for a T3 or XT369P.")
                self.select_backup(digest)
                break
        return "Backup saved. Two complete reads were identical."

    def do_download(self) -> str:
        model = self.stock_backup()["model"]
        self.label("Downloading from GitHub")
        app, meta = fetch_release(model)
        self.set_firmware(app, meta)
        return f"{meta['name']} is ready."

    def do_combine(self) -> str:
        backup, firmware = self.stock_backup(), self.firmware
        if firmware is None:
            raise FlasherError("Choose the new firmware first.")
        self.label("Combining")
        app, template, slot = (self.work / n for n in ("app.bin", "template.bin", "combined.bin"))
        if sha256_file(app) != firmware["sha256"]:
            raise FlasherError("The firmware file changed on disk. Choose it again.")
        raw = pathlib.Path(backup["path"]).read_bytes()
        if hashlib.sha256(raw).hexdigest() != backup["sha256"]:
            raise FlasherError("The backup file changed on disk. Reload the page.")
        try:
            data, converted = make_template(raw)
        except (ValueError, RuntimeError) as exc:
            raise FlasherError(f"This backup cannot be used for combining: {exc}") from exc
        template.write_bytes(data)
        slot.unlink(missing_ok=True)
        rc = self.run(["bash", str(SCRIPT_DIR / "pack_slot.sh"), str(app), str(template), str(slot)],
                      env={"MODEL": backup["model"]}, watch_meter=False)
        if rc != 0:  # pack_slot.sh can leave an unfinished file behind
            slot.unlink(missing_ok=True)
            raise FlasherError("Combining failed. See the log.")
        with self.lock:  # raw matched the hash its address was read with, so the address belongs to this image
            self.slot = {"model": backup["model"], "sha256": sha256_file(slot), "size": slot.stat().st_size,
                         "converted": converted, "version": firmware["version"], "mac": backup["mac"]}
        return "The firmware image is ready to flash."

    def do_flash(self, confirmed_model: str, confirmed_sha256: str) -> str:
        slot = self.slot
        if slot is None:
            raise FlasherError("Combine the backup and firmware first.")
        model, path = slot["model"], self.work / "combined.bin"
        if confirmed_sha256 != slot["sha256"]:
            raise FlasherError("The combined image changed after you confirmed it, perhaps in another tab. "
                               "Check it and confirm again. Nothing was written.")
        if confirmed_model != model:
            raise FlasherError(f"Confirm that the name printed on the meter is {model}.")
        if sha256_file(path) != slot["sha256"]:
            raise FlasherError("The combined file changed on disk. Combine again.")
        meter = self.one_meter()
        if meter["model"] not in (None, model):
            raise FlasherError(f"The connected meter is a {meter['model']}, but the image is for the {model}. "
                               "Nothing was written.")
        self.label("Checking the meter")
        rc = self.run([sys.executable, str(SCRIPT_DIR / "t3_flash_slot.py"), "--slot", str(path), "--model", model,
                       "--expect-mac", slot["mac"], "--expect-sha256", slot["sha256"]])
        if rc == 0:
            return "Done. The written firmware was read back and matches, and the meter is restarting."
        if rc == 8 and self.job["touched"]:
            raise FlasherError("Another meter was connected during flashing. Nothing was written to it, but the first "
                               "meter is not finished. Connect only that one and press Flash again.")
        if rc == 8:
            raise FlasherError("The backup is from a different meter. Nothing was written.")
        if not self.job["touched"]:
            raise FlasherError("The flash step stopped before writing. See the log.")
        raise FlasherError("Flashing did not finish. Keep the meter connected and press Flash again. If it no longer "
                           "answers, see docs/INSTALL.md §10.")

    # page data

    def state(self) -> dict:
        meters = find_meters()
        with self.lock:
            job = dict(self.job, log=self.job["log"][-400:]) if self.job else None
            return {"meters": meters, "setup": self.setup, "backup": self.backup, "firmware": self.firmware,
                    "backups": sorted(self.backups.values(), key=lambda b: b["time"], reverse=True),
                    "slot": self.slot, "job": job, "folder": str(self.new_backups)}


# --- web server --------------------------------------------------------------------------------


class Handler(http.server.BaseHTTPRequestHandler):
    server: "Server"

    def log_message(self, *args) -> None:
        pass

    def _send(self, status: int, body: bytes, ctype: str, extra: dict | None = None) -> None:
        self.send_response(status)
        headers = {
            "Content-Type": ctype, "Content-Length": str(len(body)), "Cache-Control": "no-store",
            "X-Content-Type-Options": "nosniff", "Referrer-Policy": "no-referrer",
            "Content-Security-Policy": "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                                       "connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; "
                                       "frame-ancestors 'none'",
            **(extra or {}),
        }
        for name, value in headers.items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def _json(self, data: dict, status: int = 200) -> None:
        self._send(status, json.dumps(data).encode(), "application/json")

    def _allowed(self) -> bool:
        # Other web pages can reach 127.0.0.1 too. They know neither the key nor can they fake the Host.
        host_ok = self.headers.get("Host") in {f"{h}:{self.server.server_port}" for h in ("127.0.0.1", "localhost")}
        key_ok = secrets.compare_digest(self.headers.get("X-Key", "").encode(), self.server.key.encode())
        if not (host_ok and key_ok):
            self._json({"error": "Open the page with the link printed in the terminal."}, 403)
            return False
        return True

    def do_GET(self) -> None:
        if self.path == "/":
            self._send(200, PAGE.read_bytes(), "text/html; charset=utf-8")
        elif not self._allowed():
            pass
        elif self.path == "/api/state":
            self._json(self.server.flasher.state())
        elif self.path in ("/api/file/backup", "/api/file/combined"):
            self._file(self.path.rsplit("/", 1)[1])
        else:
            self._json({"error": "Not found"}, 404)

    def _file(self, which: str) -> None:
        f = self.server.flasher
        try:
            if which == "combined" and (f.slot is None or f.busy()):
                raise FlasherError("There is no combined image yet.")
            path = pathlib.Path(f.current_backup()["path"]) if which == "backup" else f.work / "combined.bin"
            self._send(200, path.read_bytes(), "application/octet-stream")
        except (FlasherError, OSError) as exc:
            self._json({"error": str(exc)}, 409)

    def do_POST(self) -> None:
        self.close_connection = True  # a refused upload may leave unread data
        if not self._allowed():
            return
        f = self.server.flasher
        reserved = False
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 <= length <= DEFAULT_FLASH_SIZE:
                raise FlasherError("The file is too large. A full backup is 2 MB and an app.bin is smaller.")
            body = self.rfile.read(length)
            action = self.path.removeprefix("/api/")
            jobs = {"backup": f.do_backup, "download": f.do_download, "combine": f.do_combine}
            if action == "flash":
                confirmed = json.loads(body)
                model, digest = str(confirmed["model"]), str(confirmed["sha256"])
                jobs["flash"] = lambda: f.do_flash(model, digest)
            f.begin()
            reserved = True
            if action in jobs:
                f.start(action, jobs[action])
                reserved = False  # the job releases it
            elif action == "select":
                f.select_backup(body.decode("ascii", "replace"))
            elif action == "upload-backup":
                f.upload_backup(body)
            elif action == "upload-firmware":
                name = urllib.parse.unquote(self.headers.get("X-Name", "app.bin"))[:120]
                f.set_firmware(body, {"name": name, "source": "File from this computer, not checked against a release",
                                      "published": ""})
            else:
                self._json({"error": "Not found"}, 404)
                return
            self._json({"ok": True})
        except (FlasherError, OSError, ValueError, KeyError, TypeError) as exc:
            self._json({"error": str(exc)}, 409)
        finally:
            if reserved:
                f.op.release()


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, port: int, flasher: Flasher) -> None:
        super().__init__(("127.0.0.1", port), Handler)
        self.flasher = flasher
        self.key = secrets.token_urlsafe(24)

    @property
    def url(self) -> str:
        return f"http://127.0.0.1:{self.server_port}/#{self.key}"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Web page to back up, combine and flash an ATORCH T3 or XT369P.")
    ap.add_argument("--port", type=int, default=0, help="port on 127.0.0.1 (default: any free port)")
    ap.add_argument("--no-browser", action="store_true", help="only print the link")
    ap.add_argument("--work-dir", type=pathlib.Path, default=REPO_ROOT / "web-flasher",
                    help="folder for new backups and combined images (default: web-flasher/, ignored by git)")
    ap.add_argument("--backup-dir", type=pathlib.Path, action="append", default=[],
                    help="another folder with backups to offer, only read (backups/ is always offered)")
    args = ap.parse_args(argv)
    if not SYSFS_USB.is_dir():
        print("[t3_web] ERROR: this needs Linux, like the other flash scripts (docs/INSTALL.md §2).", file=sys.stderr)
        return 1

    flasher = Flasher(args.work_dir.expanduser().resolve(),
                      [REPO_ROOT / "backups", *(d.expanduser().resolve() for d in args.backup_dir)])
    print("[t3_web] Checking existing backups...")
    flasher.scan_backups()
    server = Server(args.port, flasher)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print(f"[t3_web] {dt.datetime.now():%H:%M} Open this link: {server.url}\n[t3_web] Press Ctrl+C to stop.", flush=True)
    if not args.no_browser:
        webbrowser.open(server.url)
    while True:
        try:
            time.sleep(3600)
        except KeyboardInterrupt:
            if not flasher.busy():
                print("\n[t3_web] Stopped.")
                return 0
            print("\n[t3_web] The meter is in use. Wait until the page says it has finished, then press Ctrl+C.")


if __name__ == "__main__":
    sys.exit(main())
