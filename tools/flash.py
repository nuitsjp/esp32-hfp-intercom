"""Wired, application-only update for the surveyed 4 MiB unit. ESP-IDF shell."""
import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from elftools.elf.elffile import ELFFile

sys.path.insert(0, str(Path(os.environ["IDF_PATH"]) / "components/partition_table"))
import gen_esp32part as table

ROOT = Path(__file__).resolve().parents[1]


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def verify_layout(raw):
    # Exactly two entries followed by the SDK checksum record and the end marker.
    check(raw[64:80] == table.MD5_PARTITION_BEGIN, "Missing partition checksum")
    try:
        parts = table.PartitionTable.from_binary(raw)
    except Exception:
        raise SystemExit("Invalid partition table") from None
    layout = sorted((p.type, p.subtype, p.offset, p.size, p.encrypted) for p in parts)
    check(layout == [(0, 0, 0x10000, 0x200000, False), (1, 2, 0x3e0000, 0x10000, False)]
          and any(p.name == "nvs" and p.type == 1 and not p.readonly for p in parts),
          "Layout mismatch")


def protected_image(build, variant):
    config = json.loads((build / "config/sdkconfig.json").read_text())
    check(variant in ("device", "probe") and not config.get("INTERCOM_LAB")
          and bool(config.get("INTERCOM_PROBE")) == (variant == "probe"), "Wrong build variant")
    required = ("ESPTOOLPY_FLASHSIZE_4MB", "BT_HFP_WBS_ENABLE", "BT_STACK_NO_LOG",
                "BTDM_CTRL_MODE_BR_EDR_ONLY", "BT_HFP_USE_EXTERNAL_CODEC",
                "BT_HFP_AUDIO_DATA_PATH_HCI", "LOG_DEFAULT_LEVEL_NONE", "ESP_SYSTEM_PANIC_SILENT_REBOOT")
    check(config.get("IDF_TARGET") == "esp32" and all(config.get(k) for k in required)
          and config.get("BTDM_CTRL_BR_EDR_MAX_SYNC_CONN") == 2, "Configuration mismatch")
    data = (build / "intercom.bin").read_bytes()
    check(0 < len(data) <= 0x200000, "Application does not fit")
    check(data[-32:] == sha256(memoryview(data)[:-32]).digest(), "Corrupt application")
    # ESP-IDF components/esptool_py/project_include.cmake sets the app ELF digest offset.
    with (build / "intercom.elf").open("rb") as f:
        check(data[0xb0:0xd0] == file_digest(f, "sha256").digest(), "Application/ELF mismatch")
        f.seek(0)
        elf = ELFFile(f)
        symbols = elf.get_section_by_name(".symtab")
        # ESP32 Elf32_Sym: st_name at byte 0, st_shndx at byte 14.
        # Scan only those fields instead of indexing every symbol in Python.
        entry = struct.Struct("<I10xH")
        check(elf.elfclass == 32 and elf.little_endian and symbols
              and symbols["sh_type"] == "SHT_SYMTAB" and symbols["sh_entsize"] == entry.size,
              "Unexpected ELF symbol table")
        names = symbols.stringtable.data()
        required_names = {b"esp_hf_ag_audio_connect", b"ic_pair_allowed",
                          b"esp_bt_gap_remove_bond_device", b"esp_bt_gap_start_discovery",
                          b"esp_hf_ag_volume_control", f"ic_build_{variant}".encode()}
        for offset, section in entry.iter_unpack(symbols.data()):
            if section and names.startswith((b"esp_", b"ic_"), offset):
                required_names.discard(names[offset:names.index(b"\0", offset)])
        check(not required_names, "Not the protected application")
    return data


def rom_query(port, operation, *args):
    # Keep the tool in a separate process. Do not relay identifiers from its output.
    reset = "default_reset" if operation == "flash_id" else "no_reset"
    result = subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "--port", port,
                             "--connect-attempts", "3", "--before", reset, "--after", "no_reset",
                             "--no-stub", operation, *args], capture_output=True)
    check(result.returncode == 0, f"Cannot verify device with {operation}")
    return result.stdout.splitlines()


def status_word(port, address):
    lines = rom_query(port, "read_mem", address)
    values = [line for line in lines if line.startswith(address.encode() + b" = ")]
    check(len(values) == 1 and re.fullmatch(rb"0x[0-9a-f]{8} = 0x[0-9a-f]{8}", values[0]),
          "Unexpected protection status")
    return int(values[0][-8:], 16)


def inspect(port):
    info = rom_query(port, "flash_id")
    sizes = [line for line in info if line.startswith(b"Detected flash size:")]
    check(sizes == [b"Detected flash size: 4MB"], "Not the surveyed 4 MiB flash")
    # ESP32 block 0 only. See reg_base.h, efuse_reg.h and esp_efuse_table.csv in IDF.
    count = (status_word(port, "0x3ff5a000") >> 20) & 0x7f
    boot = status_word(port, "0x3ff5a018") & 0x30
    check(count.bit_count() % 2 == 0 and boot == 0, "Unexpected protection configuration")
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "table.bin"
        rom_query(port, "read_flash", "--flash_size", "4MB", "--no-progress",
                  "0x8000", hex(table.MAX_PARTITION_LENGTH), str(path))
        check(path.is_file() and path.stat().st_size == table.MAX_PARTITION_LENGTH,
              "Missing or incomplete partition table")
        verify_layout(path.read_bytes())
    print("ESP32 4 MiB, table verified. App [0x10000,0x210000), NVS [0x3e0000,0x3f0000)")


def run():
    cli = argparse.ArgumentParser()
    cli.add_argument("port")
    cli.add_argument("variant", choices=["device", "probe"])
    cli.add_argument("--preserved", action="store_true", required=True,
                     help="Target identified and custodian confirmed recovery")
    args = cli.parse_args()
    build = ROOT / ("build-" + args.variant)
    data = protected_image(build, args.variant)
    print(args.variant, "bytes", len(data), "sha256", sha256(data).hexdigest())
    inspect(args.port)
    proc = subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32", "--port", args.port,
                           "--baud", "460800", "--before", "no_reset", "--after", "hard_reset",
                           "write_flash", "0x10000", str(build / "intercom.bin")], capture_output=True)
    for line in proc.stdout.decode(errors="replace").splitlines():
        if line.startswith(("Flash will be erased from", "Wrote ", "Hash of data", "Hard resetting")):
            print(line)
    check(proc.returncode == 0 and b"Hash of data verified" in proc.stdout,
          f"Application update not verified (esptool {proc.returncode})")


if __name__ == "__main__":
    run()
