"""Read only the intercom's approved diagnostics. Never forward boot or stack logs."""
import argparse
from contextlib import contextmanager
import re
import sys
import time

import serial

COMMANDS = "?OABDERXSLM"
RECORD = re.compile(r"IC2 [a-f0-9]{8} \d+ \d+ (A|B|AB|CALL|PATH)( -?\d+){47}")
STATUS = re.compile(r"INTERCOM 0\.2\.10 (?:AUTO|OFF) reset=\d+|EV( -?\d+){5}|PROBE( \d+){5}|"
                    r"STATE \d+ [A-Z0-9 ]{1,12}|INIT_ERROR \d+")


@contextmanager
def connection(port):
    with serial.Serial(port=None, baudrate=115200, timeout=0.25) as uart:
        uart.dtr = uart.rts = False
        uart.port = port
        uart.open()
        yield uart


def send(uart, command):
    if len(command) != 1 or command not in COMMANDS:
        raise ValueError("Invalid probe command")
    uart.write(f"\nIC{command}\n".encode("ascii"))


def records(uart, seconds, events=None):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        line = uart.readline(512).decode("ascii", errors="replace").strip()
        if RECORD.fullmatch(line) or STATUS.fullmatch(line):
            if events is not None:
                print(line, file=events, flush=True)
            yield line


def load_test(uart, command, seconds, output, minutes=0):
    """Load the first 60 intervals and keep the same trial running for the requested time."""
    from evidence import connected, continuous, parse

    mode, action = {"A": ("A", 1), "B": ("B", 2), "S": ("PATH", 3)}[command]
    send(uart, "?")
    for line in records(uart, 4):
        if line.startswith("PROBE 3 ") and line.split()[3] == "0" and line.endswith(" 2"):
            known = int(line.split()[2])
            if known & action == action:
                break
    else:
        raise SystemExit("FAIL need idle identified probe")
    previous = None
    replies = pending = 0
    worst = 0
    send(uart, command)
    try:
        for line in records(uart, seconds):
            print(line, file=output, flush=True)
            if line.startswith(("INTERCOM", "INIT_ERROR")):
                raise SystemExit("FAIL restart")
            if line.startswith("PROBE "):
                if not pending or line != f"PROBE 3 {known} 2 {action} 2":
                    raise SystemExit("FAIL unexpected status")
                replies += 1
                pending -= 1
                if not pending:
                    worst = max(worst, time.monotonic() - start)
            if not line.startswith("IC2 "):
                continue
            sample = parse(line)
            if pending:
                raise SystemExit("FAIL missing status before next sample")
            if not connected(sample, mode):
                if previous or sample.phase in (2, 3, 4):
                    raise SystemExit("FAIL inactive during load")
                continue
            if previous and not continuous(previous, sample, mode):
                raise SystemExit("FAIL interrupted during load")
            if previous is None:
                first_ms = sample.ms
            previous = sample
            if replies == 300:
                if sample.ms - first_ms >= minutes * 60000:
                    break
                continue
            for _ in range(5):
                send(uart, "?")
            start = time.monotonic()
            pending = 5
        else:
            raise SystemExit("FAIL incomplete load trial")
    finally:
        send(uart, "E")
    for line in records(uart, 35):
        if line.startswith("IC2 "):
            end = parse(line)
            if (end.boot == previous.boot and end.phase == 0 and not end.live
                    and all(d["handle"] == 65535 and not d["queued"] for d in end.sides)):
                return f"sent 300 received {replies} max_ms {worst * 1000:.2f}"
    raise SystemExit("FAIL did not stop")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("port")
    parser.add_argument("seconds", type=float)
    parser.add_argument("command", nargs="?", choices=list(COMMANDS))
    parser.add_argument("--load", action="store_true", help="Issue 60 bursts of 5 queries in an A, B or S trial")
    parser.add_argument("--minutes", type=int, default=0, help="Minimum active time in a --load trial")
    args = parser.parse_args()
    if args.minutes < 0 or (args.minutes and not args.load):
        parser.error("--minutes requires --load and a non-negative duration")
    if args.load and args.command not in ("A", "B", "S"):
        parser.error("--load requires A, B or S")
    with connection(args.port) as uart:
        if args.load:
            print(load_test(uart, args.command, args.seconds, sys.stdout, args.minutes), file=sys.stderr)
        else:
            if args.command:
                send(uart, args.command)
            for entry in records(uart, args.seconds):
                print(entry, flush=True)
