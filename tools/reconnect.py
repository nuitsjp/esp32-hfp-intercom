"""Reopen both paths after a local single-peer disconnect, on the protected probe only."""
import argparse
from contextlib import nullcontext
from pathlib import Path

from evidence import connected, continuous, parse
from observe import connection, records, send


def samples(uart, boot, seconds, events=None):
    for line in records(uart, seconds, events):
        if line.startswith("INTERCOM"):
            raise SystemExit("FAIL reboot")
        if not line.startswith("IC2"):
            continue
        sample = parse(line)
        if boot != sample.boot or sample.known != 3 or sample.page != 3 or sample.mismatch or sample.phase == 4:
            raise SystemExit("FAIL reset, missing identity, mismatch or fault")
        if sample.mode == "CALL" and sample.phase != 0:
            raise SystemExit("A local call is in progress")
        yield sample
    raise SystemExit("FAIL timeout waiting for state")


def open_path(uart, boot, old_epoch, events=None):
    send(uart, "S")
    prev = None
    intervals = 0
    for s in samples(uart, boot, 65, events):
        if prev is None and (s.epoch == old_epoch or s.phase == 1):
            continue
        if not connected(s, "PATH") or (prev and not continuous(prev, s, "PATH")):
            raise SystemExit("FAIL path setup or uninterrupted recovery")
        if prev:
            intervals += 1
        if intervals == 3:
            return s
        prev = s


def trial(uart, events=None):
    send(uart, "?")
    ready = False
    for line in records(uart, 4, events):
        if line.startswith("PROBE 3 3 0 ") and line.endswith(" 2"):
            ready = True
        if ready and line.startswith("IC2"):
            initial = parse(line)
            if initial.phase == 0 and initial.page == 3 and initial.known == 3:
                break
    else:
        raise SystemExit("Need idle probe with both devices identified")
    boot = initial.boot
    active = open_path(uart, boot, initial.epoch, events)
    failures = sum(d["fail"] for d in active.sides)
    print("round,side,down_ms,ready_ms,heap,floor,A_to_B,B_to_A,A_fail,B_fail", flush=True)
    for n in range(20):
        i = n % 2
        send(uart, "LM"[i])
        for stopped in samples(uart, boot, 42, events):
            if stopped.phase == 0 and stopped.sides[i]["link"] == 0:
                if stopped.sides[1-i]["link"] != 2 or stopped.live or any(
                        d["queued"] or d["handle"] != 65535 for d in stopped.sides):
                    raise SystemExit("FAIL peer control or stale audio")
                break
        active = open_path(uart, boot, stopped.epoch, events)
        fail_a, fail_b = (d["fail"] for d in active.sides)
        failures += fail_a + fail_b
        print(n//2 + 1, "AB"[i], stopped.ms, active.ms, active.heap, active.floor,
              active.sides[1]["relay"], active.sides[0]["relay"], fail_a, fail_b, sep=",", flush=True)
    send(uart, "E")
    for s in samples(uart, boot, 12, events):
        if s.phase == 0 and not s.live and all(d["link"] == 2 for d in s.sides):
            if failures:
                raise SystemExit(f"FAIL {failures} transmit failures during path setup or recovery")
            print("PASS 10+10 local disconnects, same boot, both paths recovered, no TX failures")
            return


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("port")
    parser.add_argument("--events", type=Path, help="Create a log of the filtered probe events and samples")
    args = parser.parse_args()
    with (args.events.open("x", encoding="ascii") if args.events else nullcontext()) as events:
        with connection(args.port) as port:
            trial(port, events)
