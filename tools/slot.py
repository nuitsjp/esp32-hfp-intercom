# /// script
# requires-python = ">=3.11"
# dependencies = ["esptool==5.7.0"]
# ///
"""Use only the blank app1 and the second OTA selector of this board layout."""
import argparse
import binascii
import struct
from pathlib import Path

import esptool


def selector(seq):
    raw = struct.pack("<I", seq)
    return raw + b"\xff" * 24 + struct.pack("<I", binascii.crc32(raw, 0xFFFFFFFF))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["install", "original"])
    parser.add_argument("port")
    parser.add_argument("backup", type=Path)
    parser.add_argument("--build", type=Path, default=Path("build"))
    args = parser.parse_args()
    original = args.backup.read_bytes()
    table = (args.build / "partition_table/partition-table.bin").read_bytes()
    image = (args.build / "intercom.bin").read_bytes() if args.action == "install" else None
    saved = original[0xF000:0x10000]
    active = selector(2) + saved[32:]
    if (len(original) != 0x400000 or original[0x8000:0x8C00] != table
            or original[0xE000:0xE020] != selector(1)
            or original[0x150000:0x290000] != b"\xff" * 0x140000
            or (image is not None and not 0 < len(image) <= 0x140000)):
        raise SystemExit("Unsupported original image, partition table or app size")

    with esptool.detect_chip(args.port) as rom:
        if rom.CHIP_NAME != "ESP32" or bytes(rom.read_mac()).hex() != args.backup.parent.name:
            raise SystemExit("Backup folder must match the connected ESP32 base MAC")
        esp = rom.run_stub()
        try:
            esp.change_baud(230400)
            esptool.attach_flash(esp)
            esptool.verify_flash(esp, [(0x8000, table), (0xE000, original[0xE000:0xF000]),
                                      (0x10000, original[0x10000:0x150000])])
            current = esptool.read_flash(esp, 0xF000, 4096, no_progress=True)
            if current not in (saved, active):
                raise SystemExit("Unexpected OTA selector")
            if image is not None:
                name = esptool.read_flash(esp, 0x150050, 32, no_progress=True)
                if name != b"intercom".ljust(32, b"\0"):
                    esptool.verify_flash(esp, [(0x150000, original[0x150000:0x290000])])
                esptool.write_flash(esp, [(0x150000, image)], no_progress=True)
                esptool.verify_flash(esp, [(0x150000, image)])
            target = active if image is not None else saved
            if current != target:
                esptool.write_flash(esp, [(0xF000, target)], no_progress=True)
                esptool.verify_flash(esp, [(0xF000, target)])
        finally:
            esptool.reset_chip(esp)


if __name__ == "__main__":
    main()
