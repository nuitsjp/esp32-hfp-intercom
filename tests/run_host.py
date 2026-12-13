# /// script
# requires-python = ">=3.11"
# dependencies = ["pyserial==3.5"]
# ///
"""Run the controller-free image over USB. Capture the device output on stdout."""
import argparse
import time

import serial


def run(port, hour, display):
    with serial.Serial(port, 115200, timeout=1) as device:
        device.dtr = False
        device.rts = True
        time.sleep(0.12)
        device.reset_input_buffer()
        device.rts = False
        deadline = time.monotonic() + 40
        started = quick_ok = long_started = False
        while time.monotonic() < deadline:
            line = device.readline().decode("utf-8", errors="replace").rstrip()
            if line == "HOST begin controller=disabled nvs=memory":
                if started:
                    raise SystemExit("Unexpected restart")
                started = True
            if not started or not line:
                continue
            print(line, flush=True)
            if "HOST FAIL" in line or "Guru Meditation" in line or "abort()" in line:
                raise SystemExit("Host test failed")
            if line == "HOST PASS reconnect_A=10 reconnect_B=10 radio=off":
                quick_ok = True
                if not (hour or display):
                    return
            if line == "HOST send h for 60 min or d for display" and quick_ok and not long_started:
                device.write(b"h" if hour else b"d")
                long_started = True
                deadline = time.monotonic() + (3650 if hour else 90)
            if long_started and line == ("HOST 60min PASS radio=off" if hour else "HOST display PASS radio=off"):
                return
        raise SystemExit("Timed out waiting for host test output")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--hour", action="store_true", help="also run the 60-minute test")
    mode.add_argument("--display", action="store_true", help="also run the 1-minute LCD load test")
    args = parser.parse_args()
    run(args.port, args.hour, args.display)
