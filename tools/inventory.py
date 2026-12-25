"""List app input files for review. Run from an activated ESP-IDF shell on Windows."""
import argparse
import collections
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
IDF = Path(os.environ["IDF_PATH"]).resolve()
TOOLS = Path(os.environ["IDF_TOOLS_PATH"]).resolve()
SBC = IDF / "components/bt/host/bluedroid/external/sbc"


def contributors(build):
    # Exclude discarded inputs, zero-length and debug sections. Include RAM and RTC.
    member = re.compile(r"\s(0x[\da-f]+)\s+(0x[\da-f]+)\s+([^\s()]+\.a)\(([^\s()]+)\)")
    members = set()
    with (build / "intercom.map").open(encoding="utf8") as lines:
        for line in lines:
            if line.strip() == "Linker script and memory map":
                break
        for line in lines:
            if line.startswith("Cross Reference Table"):
                break
            if ".a(" in line and (match := member.search(line)):
                addr, size, lib, obj = match.groups()
                if int(size, 16) and 0x30000000 <= int(addr, 16) < 0x60000000:
                    members.add((lib, obj))
    if not members:
        raise SystemExit("Unrecognized map")
    commands = collections.defaultdict(list)
    for c in json.loads((build / "compile_commands.json").read_text(encoding="utf8")):
        obj = Path(c["output"])
        if obj.parts[0] == "esp-idf":
            commands[(obj.parts[1], obj.name)].append((obj.as_posix(), Path(c["file"])))
    sources = {}
    for lib, obj in members:
        if not lib.startswith("esp-idf/"):
            yield Path(lib).resolve(), "archive"
            continue
        candidates = commands[(Path(lib).parts[1], obj)]
        if not candidates:
            raise SystemExit(f"No compiler input for {lib}({obj})")
        for target, path in candidates:
            yield path, "source" if len(candidates) == 1 else "same-name"
            sources[target] = path.as_posix()
    # Only linked objects matter. A common header is one input per build.
    missing = set(sources)
    includes = set()
    with subprocess.Popen(["ninja", "-C", build, "-t", "deps"], stdout=subprocess.PIPE,
                          encoding="utf8") as proc:
        source = None
        for line in proc.stdout:
            if ": #deps " in line:
                target = line.split(": #deps ", 1)[0]
                source = sources.get(target)
            elif source and line.startswith("    "):
                missing.discard(target)
                name = line.strip()
                if name != source or name.endswith((".h", ".hpp", ".inc", ".inl")):
                    includes.add(name)
        if proc.wait():
            raise SystemExit("Cannot read Ninja dependencies")
    if missing:
        raise SystemExit(f"No include data for {min(missing)}")
    for name in includes:
        yield Path(name), "include"
    print(build.name, len(members), "nonempty archive members,",
          len({lib for lib, _ in members}), "libraries")


def label(p):
    if p.is_relative_to(IDF):
        return "idf/" + p.relative_to(IDF).as_posix()
    if p.is_relative_to(TOOLS):
        return "tools/" + p.relative_to(TOOLS).as_posix()
    if p.is_relative_to(ROOT):
        return "app/" + p.relative_to(ROOT).as_posix()
    raise SystemExit("Unrecognized dependency root")


def license_hint(name, data):
    if name == "app/generated/silence.h":
        return "Apache-2.0/indices0"
    if name == "app/generated/vectors.h":
        return "test-data/SDK-encoder"
    if name == "app/generated/tones.h":
        return "notifications/SDK-encoder"
    if name.startswith("app/build-"):
        return "IDF-generated"
    if name.startswith("app/"):
        return "Apache-2.0/project"
    if name.endswith(".a"):
        if name.endswith(("/libbtdm_app.a", "/libcoexist.a", "/libphy.a", "/librtc.a")):
            return "Apache-2.0/component-LICENSE"
        if name.endswith("/libxt_hal.a"):
            return "review-Xtensa"
        if name.endswith("/libc.a"):
            return "review-COPYING.NEWLIB"
        if name.endswith(("/libgcc.a", "/libstdc++.a")):
            return "review-COPYING.RUNTIME"
        return "review-archive"
    header = data[:6000].decode("utf8", errors="replace")
    spdx = re.findall(r"SPDX-License-Identifier:\s*([^\r\n*]+)", header)
    if spdx:
        return " | ".join(sorted({s.strip() for s in spdx}))
    if "Apache License, Version 2.0" in header or "Apache License 2.0" in header:
        return "Apache-2.0/header"
    if "Permission is hereby granted, free of charge" in header:
        return "review-MIT-style"
    if "Redistribution and use" in header:
        return "review-BSD-style"
    if "GCC Runtime Library Exception" in header:
        return "review-COPYING.RUNTIME"
    return "review-header"


def collect(builds, output):
    files = collections.defaultdict(lambda: (set(), set()))
    for variant in builds:
        for p, kind in contributors(ROOT / ("build-" + variant)):
            uses, kinds = files[p]
            uses.add(variant)
            kinds.add(kind)
    files[SBC / "plc/sbc_plc.c"] = (set(builds), {"indices0"})
    for part in ("encoder", "decoder"):
        for directory, pattern in (("srce", "*.c"), ("srce", "*.inc"), ("include", "*.h")):
            for p in (SBC / part / directory).glob(pattern):
                files[p] = ({"host"}, {"vector-candidate"})
    totals = collections.Counter()
    lines = []
    for p, (builds, kinds) in files.items():
        name = label(p)
        data = p.read_bytes()
        hint = license_hint(name, data)
        totals[hint] += 1
        lines.append("\t".join((name, ",".join(sorted(builds)), ",".join(sorted(kinds)),
                                hint, hashlib.sha256(data).hexdigest())))
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("path\tuses\tinput\tlicense_hint\tsha256\n" + "\n".join(sorted(lines)) + "\n",
                      encoding="utf8", newline="\n")
    print(len(lines), "inputs")
    print(dict(totals.most_common()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    collect(["device", "probe", "lab"], args.output)
