"""Evaluate one uninterrupted IC2 observation window. No acoustic inference."""
import argparse
import csv
from dataclasses import dataclass
from itertools import pairwise
from pathlib import Path
import re

FIELDS = ("link handle role width ready rx bad valid relay tx fail done drop "
          "empty gap_ms max_age startup_ms bad_ms queued").split()
ROUTED = ("PATH", "CALL")
SIDE_START = (9, 9 + len(FIELDS))
BAD_INDEX = tuple(start + FIELDS.index("bad") for start in SIDE_START)


@dataclass
class Sample:
    boot: str
    ms: int
    epoch: int
    mode: str
    phase: int
    live: int
    heap: int
    floor: int
    work: int
    panel: int
    known: int
    page: int
    mismatch: int
    sides: list


def fields(line):
    v = line.split()
    if len(v) != 52 or v[0] != "IC2" or not re.fullmatch("[0-9a-f]{8}", v[1]):
        raise ValueError("bad IC2 record")
    return v[1], int(v[2]), int(v[3]), v[4], list(map(int, v[5:]))


def parse(line):
    boot, ms, epoch, mode, numbers = fields(line)
    sides = [dict(zip(FIELDS, numbers[i:i+len(FIELDS)], strict=True)) for i in SIDE_START]
    return Sample(boot, ms, epoch, mode, *numbers[:9], sides)


def selected(mode):
    return (0,) if mode == "A" else (1,) if mode == "B" else (0, 1)


def connected(s, mode):
    pages = (2, 4) if mode == "CALL" else (3,)
    if s.mode != mode or s.phase != 2 or s.page not in pages or s.mismatch or s.live != (mode in ROUTED):
        return False
    if not (0 < s.floor <= s.heap and 0 < s.known <= 3 and 0 <= s.ms and 0 < s.epoch):
        return False
    active = selected(mode)
    for i, d in enumerate(s.sides):
        if any(value < 0 for key, value in d.items() if key != "role"):
            return False
        if i not in active:
            if d["link"] >= 3 or d["handle"] != 65535 or d["rx"] or d["tx"]:
                return False
            continue
        if not s.known & (1 << i) or d["link"] != 4 or d["ready"] != 1:
            return False
        if d["handle"] >= 65535 or d["role"] not in (0, 1) or d["width"] not in (30, 60):
            return False
        if d["relay"] > d["tx"] or d["tx"] + d["fail"] > d["rx"] or d["done"] > d["tx"]:
            return False
        if d["valid"] + d["bad"] > d["rx"] or d["queued"] > 3 or d["max_age"] >= 24:
            return False
        if mode not in ROUTED and d["relay"]:
            return False
    return s.sides[0]["handle"] != s.sides[1]["handle"]


def continuous(a, b, mode):
    if (a.boot, a.epoch) != (b.boot, b.epoch) or not 1000 <= b.ms - a.ms <= 1100:
        return False
    if b.floor > a.floor:
        return False
    for i in selected(mode):
        x, y = a.sides[i], b.sides[i]
        if any(x[k] != y[k] for k in ("handle", "width", "startup_ms")):
            return False
        if any(y[k] < x[k] for k in FIELDS[5:-1]):
            return False
        if any(y[k] == x[k] for k in ("rx", "valid", "tx", "done")):
            return False
        if y["bad"] - x["bad"] > y["rx"] - x["rx"]:
            return False
        if mode in ROUTED and y["relay"] == x["relay"]:
            return False
    return True


def longest(lines, mode, *, strict=False):
    best, run = [], []
    for line in lines:
        if strict and line.startswith(("INTERCOM", "INIT_ERROR")):
            raise SystemExit("FAIL interruption: reboot or initialization error")
        if not line.startswith("IC2"):
            if mode == "CALL" and line.strip() in ("STATE 2 OK", "STATE 4 OK"):
                continue  # Opening and closing the volume panel keeps the same audio session.
            if line.startswith(("INTERCOM", "STATE", "INIT_ERROR", "EV 7 3 ", "EV 7 2 ")):
                if strict and run:
                    raise SystemExit("FAIL interruption: state or connection event")
                run = []
            continue
        try:
            s = parse(line)
        except ValueError:
            if strict:
                raise SystemExit("FAIL interruption: unreadable sample")
            run = []
            continue
        if mode == "PATH" and s.mode == mode and s.mismatch:
            raise SystemExit("FAIL path body mismatch")
        if not connected(s, mode):
            if strict and (run or s.phase in (2, 3, 4)):
                raise SystemExit("FAIL interruption: not continuously active")
            run = []
            continue
        if run and not continuous(run[-1], s, mode):
            if strict:
                raise SystemExit("FAIL interruption: discontinuous sampling or data")
            run = []
        run.append(s)
        if not best or run[-1].ms - run[0].ms > best[-1].ms - best[0].ms:
            best = run
    return best


def probe_records(lines, run, sides):
    """Each EV 14 belongs to the next snapshot, including during preparation."""
    events, pending = [], {}
    first = previous = None
    count = 0
    for line in lines:
        if line.startswith(("INTERCOM", "INIT_ERROR")):
            raise SystemExit("FAIL probe: restart or initialization error")
        if line.startswith(("EV 8 2 ", "EV 13 ", "EV 6 ", "EV 2 ", "EV 15 ", "EV 5 ", "EV 7 3 ", "EV 14 ")):
            try:
                event = tuple(map(int, line.split()[1:]))
            except ValueError:
                raise SystemExit("FAIL probe: unreadable event")
            if len(event) != 5:
                raise SystemExit("FAIL probe: incomplete event")
            if event[0] == 14:
                if event[1] in pending:
                    raise SystemExit("FAIL probe: repeated error counters")
                pending[event[1]] = event[2:]
            else:
                events.append(event)
        if not line.startswith("IC2 "):
            continue
        try:
            # The window already holds the decoded sides. Check the second
            # pass against the file without rebuilding two dicts per record.
            boot, ms, _, _, numbers = fields(line)
        except ValueError:
            raise SystemExit("FAIL probe: unreadable sample")
        phase = numbers[0]
        if boot != run[0].boot or phase in (3, 4):
            raise SystemExit("FAIL probe: earlier session or restart")
        if phase == 2:
            if count >= len(run) or ms != run[count].ms:
                raise SystemExit("FAIL probe: earlier session or restart")
            for i in sides:
                values = pending.get(i)
                if (not values or min(values) < 0 or sum(values) != numbers[BAD_INDEX[i]]
                        or previous and any(x < y for x, y in zip(values, previous[i]))):
                    raise SystemExit(f"FAIL probe: error counters at {ms}")
            if not count:
                first = pending
            previous = pending
            count += 1
        pending = {}
    if count != len(run):
        raise SystemExit("FAIL probe: missing samples")
    return events, first, previous


def verify_probe(lines, run, mode):
    """Bind the serialized AG openings to the actual links of one probe trial."""
    first = run[0]
    sides = selected(mode)
    events, before, after = probe_records(lines, run, sides)
    if len(events) != 7 * len(sides):
        raise SystemExit("FAIL probe: incomplete or repeated audio setup")
    slots = set()
    report = []
    for n, i in enumerate(sides):
        request, role, result, link, timing, codec, opened = events[n*7:n*7+7]
        d = first.sides[i]
        width, handle = d["width"], d["handle"]
        scb, prior = role[1:3]
        if (request != (8, 2, i, 1, ("CALL", "A", "B", "AB", "PATH").index(mode))
                or role != (13, scb, prior, 2, 0) or scb not in (1, 2) or scb in slots
                or prior not in (0, 1) or result[:3] != (6, 0, handle)
                or link != (2, 2, 3, width, width) or codec != (5, 2, 2, 2, 3)
                or timing[:2] != (15, scb) or timing[2] <= 0 or timing[3] < 0 or timing[4] != 0
                or opened != (7, 3, i, 3, handle)):
            raise SystemExit(f"FAIL probe: {'AB'[i]} link, codec or identity")
        slots.add(scb)
        if len(sides) == 1 and any(s.sides[1-i]["link"] for s in run):
            raise SystemExit("FAIL probe: other control connected in solo trial")
        if run[-1].sides[i]["fail"]:
            raise SystemExit(f"FAIL probe: {'AB'[i]} transmit failure")
        status, length, framing = (y-x for x, y in zip(before[i], after[i]))
        report.append(f"{'AB'[i]} SCB={scb} pre_role={prior} eSCO mSBC handle={handle} bytes={width} "
                      f"interval={timing[2]} retrans_window={timing[3]} "
                      f"status_bad={status} length_bad={length} format_bad={framing}")

    # In 60-byte mode each callback accounts for a whole frame. A split frame
    # can straddle adjacent samples, so don't equate its packet and frame counts.
    if all(first.sides[i]["width"] == 60 for i in sides):
        for a, b in pairwise(run):
            def delta(i, key):
                return b.sides[i][key] - a.sides[i][key]
            for i in sides:
                if (delta(i, "rx") != delta(i, "valid") + delta(i, "bad")
                        or delta(i, "tx") != delta(i, "rx")):
                    raise SystemExit(f"FAIL probe: packet totals at {b.ms}")
                if mode in ROUTED and (
                        delta(i, "tx") != delta(i, "relay") + delta(i, "empty")
                        or delta(i, "valid") != delta(i, "drop") + delta(i, "queued") + delta(1-i, "relay")):
                    raise SystemExit(f"FAIL probe: opposite path totals at {b.ms}")
        report.append("PASS 60-byte packet and frame accounting")
    return "\n".join(report)


def summarize(run, mode):
    if not run:
        return "no continuous data"
    a, b = run[0], run[-1]
    span = b.ms - a.ms
    result = [f"{mode} {a.ms}..{b.ms} ms, {len(run)-1} intervals, duration_ms={span} "
              f"heap={min(s.heap for s in run)} minimum={b.floor}"]
    if span:
        result.append(" ".join(f"{k}_us_per_s={((getattr(b,k)-getattr(a,k)) % 2**32)*1000/span:.1f}"
                               for k in ("work", "panel")))
    for i in selected(mode):
        x, y = a.sides[i], b.sides[i]
        delta = {k: y[k] - x[k] for k in FIELDS[5:14]}
        result.append(f"{'AB'[i]} handle={y['handle']} roles={sorted({s.sides[i]['role'] for s in run})} "
                      f"bytes={y['width']} " + " ".join(f"{k}={v}" for k, v in delta.items())
                      + f" bad_rate={delta['bad']/max(delta['rx'], 1):.5%}"
                      + f" peak_queue={max(s.sides[i]['queued'] for s in run)}"
                      + " link_total " + " ".join(f"{k}={y[k]}" for k in FIELDS[14:18]))
    return "\n".join(result)


def write_table(file, run, mode):
    """Summarize up to 60 consecutive one-second intervals per row and side."""
    rows = csv.writer(file, delimiter="\t", lineterminator="\n")
    rows.writerow(["mode", "from_ms", "to_ms", "intervals", "side", "handle", "roles", "width",
                   *FIELDS[5:14], "min_rx", "min_valid", "min_tx", "min_done", "min_relay",
                   "max_queue_sampled", "max_age_ms", "gap_ms", "bad_ms", "min_heap", "floor",
                   "work_us", "panel_us"])
    step = 60 if len(run) > 120 else 1
    for start in range(0, len(run)-1, step):
        chunk = run[start:start+step+1]
        a, b = chunk[0], chunk[-1]
        for i in selected(mode):
            states = [s.sides[i] for s in chunk]
            x, y = states[0], states[-1]
            rows.writerow([mode, a.ms, b.ms, len(chunk)-1, "AB"[i], x["handle"],
                           ",".join(map(str, sorted({s["role"] for s in states}))), x["width"],
                           *(y[k]-x[k] for k in FIELDS[5:14]),
                           *(min(v[k]-u[k] for u, v in zip(states, states[1:]))
                             for k in ("rx", "valid", "tx", "done", "relay")),
                           max(s["queued"] for s in states), y["max_age"], y["gap_ms"], y["bad_ms"],
                           min(s.heap for s in chunk), b.floor, (b.work-a.work) % 2**32,
                           (b.panel-a.panel) % 2**32])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("file", type=Path)
    parser.add_argument("mode", choices=["A", "B", "AB", "CALL", "PATH"])
    parser.add_argument("--minutes", type=int, default=0, help="Also require this uninterrupted duration")
    parser.add_argument("--table", type=Path, help="Create a counter-only TSV for the accepted window")
    parser.add_argument("--probe", action="store_true", help="Check setup events and counts for one probe trial")
    args = parser.parse_args()
    if args.minutes < 0:
        parser.error("minutes must be non-negative")
    with args.file.open(encoding="utf-8-sig") as f:
        window = longest(f, args.mode, strict=args.probe or args.minutes > 0)
    print(summarize(window, args.mode))
    if len(window) < 31:
        raise SystemExit("INSUFFICIENT: need 30 consecutive intervals")
    if window[-1].ms - window[0].ms < args.minutes * 60000:
        raise SystemExit(f"INSUFFICIENT: need {args.minutes} uninterrupted minutes")
    if args.probe:
        with args.file.open(encoding="utf-8-sig") as f:
            print(verify_probe(f, window, args.mode))
    if args.table:
        with args.table.open("x", encoding="utf8", newline="") as f:
            write_table(f, window, args.mode)
    print("PASS transmission window only")
