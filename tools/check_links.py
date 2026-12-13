"""Check single-headset or dual-link traffic. This does not verify acoustic delivery."""
import argparse
from pathlib import Path
import re


def require(condition, message):
    if not condition:
        raise ValueError(message)


def values(line):
    return dict(re.findall(r"(\w+)=([^\s]+)", line))


def check(text, hour=False, display=False, single=None):
    text = re.sub(r"\x1b\[[0-9;]*m", "", text)
    lines = text.splitlines()
    offline = "HOST begin controller=disabled nvs=memory" in lines
    sides = single or "AB"
    if single:
        require(not offline and not hour and not display, "Single headset requires a device log")
    require("SYNTH begin" not in text, "Direct BTM tests have no live HFP session")
    require(not any(s in text for s in ("HOST FAIL", "Guru Meditation", "abort()")),
            "Test failed or device crashed")
    if offline:
        require(text.count("HOST begin ") == 1 and "P0 idf=" not in text, "Mixed runs or restart")
        require("HOST PASS reconnect_A=10 reconnect_B=10 radio=off" in lines, "Incomplete host test")
    else:
        require(not display, "The LCD test requires the controller-free image")
        require(text.count("P0 idf=") == 1 and "HOST " not in text, "Missing boot line or mixed runs")
    peers, slc, links, active = {}, {}, {}, set()
    pending, rows = {}, []
    clock = None
    memory = []
    for line in lines:
        if line.startswith("STATUS "):
            require(not pending, "Incomplete pair before STATUS")
            status = values(line)
            clock = int(status["ms"]) if status["radio"] == "on" else None
        if not line.startswith(("CONNECT ", "SLC ", "LINK ", "AUDIO ", "STAT ")):
            continue
        kind, side, rest = line.split(maxsplit=2)
        require(side in ("A", "B"), f"Invalid side in {line}")
        if side not in sides:
            other = values(rest)
            require(kind == "STAT" and other["slc"] == other["audio"] == "0",
                    f"Expected only headset {single}")
            continue
        if kind != "STAT":
            pending.clear()
            active.discard(side)
        if kind == "CONNECT":
            peers[side] = rest.lower()
            slc.pop(side, None)
            links.pop(side, None)
        elif kind == "SLC":
            links.pop(side, None)
            if rest.startswith("up "):
                slc[side] = values(rest)["ag"]
            else:
                slc.pop(side, None)
        elif kind == "LINK":
            links[side] = values(rest)
        elif kind == "AUDIO":
            if not rest.startswith("up "):
                links.pop(side, None)
                continue
            link = links[side]
            require(rest.startswith("up central eSCO CVSD "), "Unexpected audio mode")
            require((link["rc"], link["role"], link["type"], link["air"]) == ("0", "0", "2", "2"),
                    f"Unexpected link parameters for {side}")
            require(0 <= int(link["handle"], 16) <= 0xeff and
                    0 < int(link["rx"]) == int(link["tx"]) == int(values(rest)["pcm"]) / 2,
                    f"Unexpected audio handle or packet size for {side}")
            require(side in peers and side in slc, f"Missing connection or SLC for {side}")
            active.add(side)
            if len(active) == 2:
                require(peers["A"] != peers["B"] and slc["A"] != slc["B"], "Peer or AG reused")
                for key, base in (("handle", 16), ("index", 10)):
                    require(int(links["A"][key], base) != int(links["B"][key], base), f"Duplicate audio {key}")
            if len(active) == len(sides):
                rows = []
                memory = []
        elif len(active) == len(sides):
            data = values(rest)
            require(offline or clock is not None, "Missing radio-on STATUS")
            require((data["slc"], data["audio"], data["role"]) == ("1", "1", "0"),
                    f"Inactive or non-central {side}")
            require(data["h"] == links[side]["handle"], f"Handle changed for {side}")
            require(side not in pending, f"Unpaired STAT {side}")
            packet = {k: int(data[k]) for k in ("rx", "bad", "tx", "done", "fail", "signal", "gap_ms", "peak",
                                               "drop", "missing", "purged")}
            packet["good"] = packet["rx"] - packet["bad"]
            require(packet["good"] >= 0 and packet["done"] <= packet["tx"], "Invalid counters")
            if "initial_bad" in data:
                for key in ("no_data", "initial_bad", "longest_bad", "tone_samples"):
                    packet[key] = int(data[key])
                require(0 <= packet["no_data"] <= packet["bad"] and
                        0 <= packet["initial_bad"] <= packet["bad"] and
                        0 <= packet["longest_bad"] <= packet["bad"] - packet["initial_bad"],
                        f"Inconsistent loss counts for {side}")
                # CVSD from this controller is 16-bit, 8 kHz PCM, 2 bytes per air byte.
                period_ms = int(links[side]["rx"]) / 8
                packet["start_ms"] = period_ms * packet["initial_bad"]
                packet["max_bad_ms"] = period_ms * packet["longest_bad"]
                if "bursts" in data:
                    packet["bursts"] = int(data["bursts"])
                    packet["over100"] = int(data["over100"])
                    require(0 <= packet["over100"] <= packet["bursts"] <= packet["bad"] - packet["initial_bad"]
                            and (packet["max_bad_ms"] >= 100) == (packet["over100"] > 0),
                            f"Inconsistent burst counts for {side}")
            pending[side] = packet
            if len(pending) == len(sides):
                rows.append((clock, pending))
                if not offline and hour:
                    memory.append(tuple(int(status[k]) for k in ("heap", "low", "largest")))
                pending = {}
                clock = None

    require(len(rows) >= 2 and not pending, "Need at least two complete STAT samples per active headset")
    for (ta, a), (tb, b) in zip(rows, rows[1:]):
        require(offline or tb > ta, "Device time did not advance")
        if hour and not offline:
            require(tb - ta < 10000, "Missing five-second device samples")
        for side in sides:
            for key in ("good", "tx", "done"):
                require(b[side][key] > a[side][key], f"{side} {key} did not advance")
            for key in ("bad", "fail", "purged"):
                require(b[side][key] >= a[side][key], f"{side} {key} decreased")
    mode = "OFFLINE / simulated controller" if offline else "DEVICE LOG / radio=on"
    label = f"single {single}" if single else "paired"
    summary = [f"{mode} / {label} samples={len(rows)}"]
    if not offline:
        summary.append(f"Observed interval: {rows[-1][0] - rows[0][0]} ms")
    for side in sides:
        p = rows[-1][1][side]
        summary.append(f"{side}: " + " ".join(f"{key}={value}" for key, value in p.items()))
        if not offline:
            start = rows[0][1][side]
            diff = {k: p[k] - start[k] for k in ("rx", "bad", "good", "tx", "done", "fail", "signal",
                                                  "drop", "missing", "purged")}
            for key in ("no_data", "bursts", "over100"):
                if key in p:
                    diff[key] = p[key] - start[key]
                    require(0 <= diff[key] <= diff["bad"], f"{side} invalid interval {key}")
            summary.append(f"{side} interval: " + " ".join(f"{k}={v}" for k, v in diff.items()) +
                           f" bad_rate={100 * diff['bad'] / diff['rx']:.3f}%")
    if hour and not offline:
        require(rows[-1][0] - rows[0][0] >= 3_600_000, "Device interval shorter than 60 minutes")
        free, low, largest = zip(*memory)
        summary.append(f"60 min traffic, heap range={min(free)}..{max(free)}, "
                       f"low={min(low)}, min largest block={min(largest)} bytes")
        return "\n".join(summary)
    if hour or display:
        minutes = 60 if hour else 1
        frames = minutes * 8000
        end = "HOST 60min PASS radio=off" if hour else "HOST display PASS radio=off"
        require(lines[-1] == end, "Missing timed test completion")
        require(len(rows) == 12 * minutes, "Incomplete five-second statistics")
        require(f"PACE begin frames={frames} period_us=7500 " in text, "Wrong rate or frame count")
        if display:
            require("LCD ST7789 RDDCOLMOD=0x05" in lines, "Missing panel response")
            require("DISPLAY PASS simulated_keys=120 redraws=120 " in text, "Incomplete display test")
        marks = [values(line) for line in lines if line.startswith("PACE minute=")]
        require([int(m["minute"]) for m in marks] == list(range(1, minutes + 1)), "Missing minute samples")
        for side, count in (("A", frames + 1), ("B", frames)):
            p = rows[-1][1][side]
            require(p["rx"] == p["good"] == p["tx"] == p["done"] == count, f"{side} incomplete")
            require(not p["fail"] and not p["purged"] and not p["drop"] and p["peak"] <= 480,
                    f"{side} queue error")
            require(p["missing"] == (120 if side == "B" else 0), f"{side} unexpected silence")
        for direction in ("A->B", "B->A"):
            require(f"PACE {direction} frames={frames} " in text, f"Missing {direction} data")
        run = [values(line) for line in lines if line.startswith(f"PACE PASS frames={frames} ")]
        require(len(run) == 1 and int(run[0]["elapsed_us"]) >= minutes * 60_000_000, "Run too short")
        heap = [int(m["heap"]) for m in marks]
        summary.append(f"{minutes} min, heap range={min(heap)}..{max(heap)}, low={marks[-1]['low']} bytes")
    return "\n".join(summary)


def check_recovery(text):
    """Verify the initial pair and 10 controlled reconnects per side, in one boot."""
    require("HOST begin" not in text and text.count("P0 idf=") == 1, "Need one real device boot")
    drops = list(re.finditer(r"^SLC ([AB]) down$", text, re.M))
    require(len(drops) == 20, "Need exactly 20 dropped control links")
    for side in "AB":
        require(sum(m[1] == side for m in drops) == 10, f"Need 10 reconnects of {side}")
        peers = re.findall(rf"^CONNECT {side} (\S+)$", text, re.M)
        require(len(peers) == 11 and len(set(peers)) == 1, f"Unexpected target for {side}")
        require(text.count(f"SLC {side} up ") == 11, f"Unexpected SLC count for {side}")
        require(text.count(f"AUDIO {side} up ") == 21, f"Unexpected audio starts for {side}")
        require(text.count(f"AUDIO {side} down") == 20, f"Unexpected audio cuts for {side}")
    # Each prefix must end with a separate interval of two-way traffic.
    ends = [d.start() for d in drops] + [len(text)]
    previous_ms = -1
    for i, end in enumerate(ends):
        check(text[:end])
        block = text[ends[i-1] if i else 0:end]
        up = max(block.rfind("AUDIO A up "), block.rfind("AUDIO B up "))
        require(up >= 0, "Missing audio restart")
        times = re.findall(r"^STATUS ms=(\d+) radio=on", block[up:], re.M)
        require(len(times) >= 2 and int(times[0]) > previous_ms, "Need fresh paired samples after reconnect")
        previous_ms = int(times[-1])
        if i < len(drops):
            down = block.find(f"AUDIO {drops[i][1]} down", up)
            require(down > up, "Expected only the selected side to stop before disconnect")
            block = block[:down]
        if not i:
            continue
        side = drops[i-1][1]
        peer = "A" if side == "B" else "B"
        # The other HFP control link remains connected. Stop its eSCO only
        # after the loss, before paging the missing device, then reopen both.
        close = block.find(f"AUDIO {peer} down")
        page = block.find(f"CONNECT {side} ")
        linked = block.find(f"SLC {side} up ")
        first = block.find("AUDIO A up ")
        require(0 < close < page < linked < first < block.find("AUDIO B up "),
                f"Unexpected recovery order for {side}")
        require(f"STAT {side} slc=0 audio=0 " in block[:close] and
                f"STAT {peer} slc=1 audio=1 role=0 " in block[:close],
                f"Missing evidence of one-sided loss for {side}")
        require(all(f"STAT {s} slc=1 audio=0 " in block[linked:first] for s in "AB"),
                "Missing two control links before restarting audio")
        require(all(values(s)["slc"] == "1" for s in block.splitlines() if s.startswith(f"STAT {peer} ")),
                f"Other control link {peer} did not continue")
    return "DEVICE LOG / reconnect A=10 B=10 / 21 dual intervals / one boot"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--hour", action="store_true", help="verify 60 min of device traffic or the full host test")
    mode.add_argument("--display", action="store_true", help="check the complete 1-minute LCD test")
    mode.add_argument("--single", choices=("A", "B"), help="check a device log with just this headset")
    mode.add_argument("--recovery", action="store_true", help="check 10 reconnects per device in a single boot")
    args = parser.parse_args()
    try:
        raw = args.log.read_text(encoding="utf-8-sig")
        print(check_recovery(raw) if args.recovery else check(raw, args.hour, args.display, args.single))
    except (ValueError, KeyError) as exc:
        raise SystemExit(f"Insufficient or inconsistent evidence: {exc}") from exc
