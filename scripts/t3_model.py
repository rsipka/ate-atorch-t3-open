#!/usr/bin/env python3
"""Tell ATORCH T3, XT369P and B50 firmware images apart, so one is not flashed onto the other.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

The meters share the chip, flash key and slot format, but not the voltage and current scaling.
Images are recognised by text in the unscrambled app.bin: the *IDN? prefix of this firmware or
the Bluetooth name of the stock firmware.
"""
from __future__ import annotations

import argparse
import binascii
import lzma
import pathlib
import struct
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from patch_slot_header import transform_slot_prefix  # noqa: E402
from t3_uboot_common import APP_SLOT_OFFSET  # noqa: E402

MODELS = ("T3", "XT369P", "B50")
_MARKERS = {
    "T3": (b"ATORCH,T3,", b"\x00T3_BLE\x00"),
    "XT369P": (b"ATORCH,XT369P,", b"\x00XT369P_BLE\x00"),
    "B50": (b"ATORCH,B50,", b"\x00B50_BLE\x00"),
}
# Some stock firmware also runs on an unsupported meter with another current scale: {stock marker: that meter}
_SHARED_STOCK = {b"\x00XT369P_BLE\x00": "D5P", b"\x00B50_BLE\x00": "B369"}
T3O1_MAGIC = b"T3O1"
T3O1_HEADER_SIZE = 64


def detect_app_model(app: bytes | bytearray) -> str | None:
    """Return the model of an unscrambled app image, or None if it is unknown or ambiguous."""
    found = [m for m in MODELS if any(marker in app for marker in _MARKERS[m])]
    return found[0] if len(found) == 1 else None


def unscramble_slot(slot: bytes | bytearray) -> bytes:
    """Unscramble an image that starts at flash address 0x5000."""
    return bytes(transform_slot_prefix(slot, len(slot) - len(slot) % 32))


def detect_slot_model(slot: bytes | bytearray) -> str | None:
    """Return the model of a scrambled image that starts at flash address 0x5000."""
    return detect_app_model(unscramble_slot(slot))


def installed_app(slot: bytes | bytearray) -> bytes:
    """Return the unscrambled app.bin of an installed image read from flash address 0x5000.

    A shorter image leaves the end of the previous firmware in flash, so only the app that the header
    describes counts. Returns b"" if the header or the app's CRC is wrong, as after an interrupted write.
    """
    plain = unscramble_slot(slot)
    if len(plain) < 0x100 or not plain[16:32].startswith(b"app_area_head\0"):
        return b""
    hcrc, dcrc, offset, length = struct.unpack_from("<HHII", plain, 32)
    app = plain[offset : offset + length]
    if (not plain[48:64].startswith(b"app.bin\0") or binascii.crc_hqx(plain[34:64], 0) != hcrc
            or length == 0 or len(app) != length or binascii.crc_hqx(app, 0) != dcrc):
        return b""
    return app


def shared_stock_with(app: bytes | bytearray) -> str | None:
    """Return the unsupported meter that this unscrambled stock firmware also runs on, or None."""
    return next((other for marker, other in _SHARED_STOCK.items() if marker in app), None)


def detect_usb_model(product: str) -> str | None:
    """Return the model (also "D5P" or "B369") from the USB product name of stock firmware, else None."""
    words = product.split()  # the update bootloader reports "D5P_369P", which names no single model
    found = [m for m in (*MODELS, *_SHARED_STOCK.values()) if m in words]
    return found[0] if len(found) == 1 else None


def detect_image_model(image: bytes) -> str | None:
    """Return the model of an app.bin or a packed .t3ota file."""
    if image[:4] == T3O1_MAGIC:
        try:
            image = lzma.decompress(image[T3O1_HEADER_SIZE:], format=lzma.FORMAT_ALONE)
        except lzma.LZMAError as exc:
            raise ValueError(f"cannot unpack the .t3ota file: {exc}") from exc
    return detect_app_model(image)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Check that an app.bin is for the given meter and belongs to the OEM slot template.")
    ap.add_argument("--app", type=pathlib.Path, required=True, help="app.bin to check")
    ap.add_argument("--template", type=pathlib.Path, help="0x138000 OEM slot template")
    ap.add_argument("--model", choices=MODELS, help="meter the app.bin must be for")
    args = ap.parse_args(argv)
    if args.template is None and args.model is None:
        ap.error("give --template, --model, or both")
    try:
        app = detect_app_model(args.app.read_bytes())
        template = detect_slot_model(args.template.read_bytes()[APP_SLOT_OFFSET:]) if args.template else app
    except OSError as exc:
        print(f"[t3_model] ERROR: {exc}", file=sys.stderr)
        return 1
    if app is None or (args.model and app != args.model):
        print(f"[t3_model] ERROR: app.bin is for {app or 'an unknown model'}, expected {args.model or ', '.join(MODELS)}.",
              file=sys.stderr)
        return 1
    if app != template:
        print(f"[t3_model] ERROR: app.bin is for {app}, "
              f"but the template is from {template or 'an unknown model'}. Not packing.", file=sys.stderr)
        return 1
    print(f"[t3_model] app.bin {'and template are both' if args.template else 'is'} for {app}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
