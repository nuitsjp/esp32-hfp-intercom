"""Host-side boundary checks. No serial I/O. Requires all three builds."""
from contextlib import redirect_stdout
from subprocess import CompletedProcess
from dataclasses import replace
from pathlib import Path
import csv
import io
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import evidence
import flash
import observe
import reconnect


def record(i, mode="AB"):
    count = 100 + 130*i
    relay = count-10 if mode in evidence.ROUTED else 0
    fields = ["IC2", "abc01234", 1000*i, 3, mode, 2, int(mode in evidence.ROUTED),
              165000, 164000, 31500*i, 8100*i, 3, 2 if mode == "CALL" else 3, 0]
    for handle in (21, 36):
        fields.extend([4, handle, 0, 60, 1, count, 0, count, relay, count, 0, count-1,
                       0, 0, 11, 7, 56, 0, 1])
    return " ".join(map(str, fields))


def with_errors(rows):
    log = []
    for row in rows:
        sample = evidence.parse(row)
        for i in evidence.selected(sample.mode):
            log.append(f"EV 14 {i} {sample.sides[i]['bad']} 0 0")
        log.append(row)
    return log


class EvidenceTests(unittest.TestCase):
    def test_volume_is_the_same_call(self):
        rows = [record(i, "CALL") for i in range(4)]
        volume = rows[1].split()
        volume[12] = "4"
        rows[1:2] = ["STATE 4 OK", " ".join(volume), "STATE 2 OK"]
        self.assertEqual(4, len(evidence.longest(rows, "CALL", strict=True)))
        with self.assertRaisesRegex(SystemExit, "interruption"):
            evidence.longest(rows + ["STATE 3 OK"], "CALL", strict=True)
        self.assertFalse(evidence.connected(replace(evidence.parse(rows[0]), page=3), "CALL"))

    def test_positive(self):
        for mode in ("AB", "PATH", "CALL"):
            rows = [record(i, mode) for i in range(31)]
            self.assertTrue(all(observe.RECORD.fullmatch(s) for s in rows))
            window = evidence.longest(rows, mode)
            self.assertEqual(31, len(window))
            self.assertIn("rx=3900", evidence.summarize(window, mode))

    def test_interval_summary(self):
        buf = io.StringIO()
        window = evidence.longest([record(i, "PATH") for i in range(129)], "PATH")
        evidence.write_table(buf, window, "PATH")
        self.assertNotIn("abc01234", buf.getvalue())
        rows = list(csv.DictReader(io.StringIO(buf.getvalue()), delimiter="\t"))
        self.assertEqual([60, 60, 8], [int(r["intervals"]) for r in rows if r["side"] == "A"])
        self.assertEqual(128*130, sum(int(r["done"]) for r in rows if r["side"] == "B"))
        self.assertTrue(all(int(r["min_relay"]) == 130 for r in rows))

    def test_no_splice(self):
        rows = [record(i) for i in range(31)]
        for separator in ("INTERCOM 0.3.0 OFF reset=3", "IC2 truncated", "EV 7 3 0 0 65535",
                          "EV 7 2 1 0 0", "STATE 2 OK"):
            self.assertLess(len(evidence.longest(rows[:14]+[separator]+rows[14:], "AB")), 31)
        self.assertLess(len(evidence.longest(rows[:14]+rows[15:], "AB")), 31)
        self.assertFalse(evidence.longest(rows, "CALL"))
        a, b = (evidence.parse(s) for s in rows[:2])
        for change in (dict(epoch=5), dict(boot="00121212"), dict(ms=1101), dict(ms=999)):
            self.assertFalse(evidence.continuous(a, replace(b, **change), "AB"))
        for side in (0, 1):
            for k in ("rx", "valid", "done", "tx"):
                b = evidence.parse(rows[1])
                b.sides[side][k] = a.sides[side][k]
                self.assertFalse(evidence.continuous(a, b, "AB"))

    def test_soak_rejects_interruption_anywhere(self):
        clean = [record(i, "PATH") for i in range(40)]
        setup = ["EV 7 3 0 3 21", "EV 7 3 1 3 36"]
        self.assertEqual(40, len(evidence.longest(setup+clean, "PATH", strict=True)))
        for gap in (["INTERCOM 0.3.0 OFF reset=3"], ["EV 7 3 0 0 65535"],
                    ["IC2 truncated"], [record(5)], []):
            with self.assertRaisesRegex(SystemExit, "interruption"):
                evidence.longest(clean[:5]+gap+clean[6:], "PATH", strict=True)
        with self.assertRaisesRegex(SystemExit, "interruption"):
            evidence.longest(clean+["EV 7 2 1 0 0"], "PATH", strict=True)
        with self.assertRaisesRegex(SystemExit, "interruption"):
            evidence.longest(["INTERCOM 0.3.0 OFF reset=4"]+clean, "PATH", strict=True)

    def test_invalid_link_or_accounting(self):
        for side in (0, 1):
            for key, value in dict(ready=0, link=2, width=40, role=-1, handle=65535, bad=-1,
                                   done=200, relay=1, valid=101, queued=4, max_age=24).items():
                s = evidence.parse(record(0))
                s.sides[side][key] = value
                self.assertFalse(evidence.connected(s, "AB"), key)
        s = evidence.parse(record(0))
        s.sides[1]["handle"] = s.sides[0]["handle"]
        self.assertFalse(evidence.connected(s, "AB"))
        s = evidence.parse(record(0))
        s.known = 1
        self.assertFalse(evidence.connected(s, "AB"))

    def test_mismatch_and_one_way(self):
        line = record(0, "PATH").split()
        line[13] = "1"
        with self.assertRaisesRegex(SystemExit, "mismatch"):
            evidence.longest([record(i, "PATH") for i in range(32)]+[" ".join(line)], "PATH")
        a, b = (evidence.parse(record(i, "PATH")) for i in range(2))
        b.sides[0]["relay"] = a.sides[0]["relay"]
        self.assertFalse(evidence.continuous(a, b, "PATH"))

    def test_probe_requires_link_and_codec_events(self):
        opening = []
        for i, handle in enumerate((21, 36)):
            opening.extend([f"EV 8 2 {i} 1 3", f"EV 13 {2-i} 0 2 0", f"EV 6 0 {handle} 2 4",
                            "EV 2 2 3 60 60", f"EV 15 {2-i} 12 2 0", "EV 5 2 2 2 3", f"EV 7 3 {i} 3 {handle}"])
        rows = [record(i) for i in range(31)]
        run = evidence.longest(rows, "AB")
        rows = with_errors(rows)
        text = evidence.verify_probe(opening+rows, run, "AB")
        self.assertIn("A SCB=2", text)
        self.assertIn("B SCB=1", text)
        for j in range(len(opening)):
            with self.assertRaisesRegex(SystemExit, "incomplete"):
                evidence.verify_probe(opening[:j]+opening[j+1:]+rows, run, "AB")
        for j, bad in enumerate(("EV 8 2 1 1 3", "EV 13 1 0 2 0", "EV 6 10 21 2 4",
                                 "EV 2 2 3 30 30", "EV 15 1 12 2 0", "EV 5 2 1 2 3", "EV 7 3 1 3 21")):
            with self.assertRaisesRegex(SystemExit, "identity"):
                evidence.verify_probe(opening[:j]+[bad]+opening[j+1:]+rows, run, "AB")
        for extra in ([record(5)], ["INTERCOM 0.3.0 OFF reset=3"]):
            with self.assertRaisesRegex(SystemExit, "restart"):
                evidence.verify_probe(extra+opening+rows, run, "AB")

        for extra in ([], ["EV 14 0 0 0 1"], ["EV 14 0 0 0 0"]*2):
            with self.assertRaisesRegex(SystemExit, "error counters"):
                evidence.verify_probe(opening+extra+rows[1:], run, "AB")

    def test_probe_checks_opposite_path_counts(self):
        setup = []
        for i, handle in enumerate((21, 36)):
            setup.extend([f"EV 8 2 {i} 1 4", f"EV 13 {i+1} 0 2 0", f"EV 6 0 {handle} 2 4",
                          "EV 2 2 3 60 60", f"EV 15 {i+1} 12 2 0", "EV 5 2 2 2 3", f"EV 7 3 {i} 3 {handle}"])
        rows = [record(i, "PATH") for i in range(31)]
        run = evidence.longest(rows, "PATH")
        # A lost input leads to one B silence. One extra B input is queued.
        for s in run[1:]:
            a, b = s.sides
            a["bad"] += 1
            a["valid"] -= 1
            b["relay"] -= 1
            b["empty"] += 1
            b["queued"] += 1
            a["relay"] -= 1
            a["empty"] += 1
        rows = with_errors(rows)
        self.assertIn("PASS 60-byte", evidence.verify_probe(setup+rows, run, "PATH"))
        for key in ("valid", "tx", "relay", "empty", "queued", "drop", "fail"):
            with self.subTest(key=key), self.assertRaisesRegex(SystemExit, "FAIL probe"):
                run[-1].sides[1][key] += 1
                evidence.verify_probe(setup+rows, run, "PATH")
            run[-1].sides[1][key] -= 1

    def test_probe_solo_split_frame(self):
        setup = ["EV 8 2 1 1 2", "EV 13 1 1 2 0", "EV 6 0 36 4 4",
                 "EV 2 2 3 30 30", "EV 15 1 6 2 0", "EV 5 2 2 2 3", "EV 7 3 1 3 36"]
        rows = []
        for i in range(31):
            fields = record(i, "B").split()
            fields[14:33] = ["0", "65535", "-1"] + ["0"]*16
            fields[36] = "30"
            fields[40] = str(int(fields[40])//2)
            rows.append(" ".join(fields))
        run = evidence.longest(rows, "B", strict=True)
        rows = with_errors(rows)
        report = evidence.verify_probe(setup+rows, run, "B")
        self.assertIn("B SCB=1 pre_role=1", report)
        self.assertNotIn("60-byte", report)
        run[-1].sides[0]["link"] = 2
        with self.assertRaisesRegex(SystemExit, "other control"):
            evidence.verify_probe(setup+rows, run, "B")

    def test_load_checks_each_burst_and_stops(self):
        for minutes, loss in ((0, None), (0, "status"), (2, None), (2, "interval"), (2, "timeout")):
            commands = []
            intervals = 120 if minutes else 60

            def simulate(port, seconds):
                if commands[-1] == "?":
                    yield "PROBE 3 3 0 3 2"
                elif commands[-1] == "S":
                    for i in range(intervals + 1):
                        if loss == "timeout" and i == intervals:
                            return
                        if loss == "interval" and i == 88:
                            continue
                        yield record(i + 10, "PATH")
                        if i < 60:
                            for _ in range(4 if loss == "status" and i == 2 else 5):
                                yield "PROBE 3 3 2 3 2"
                elif commands[-1] == "E":
                    fields = record(intervals + 11, "PATH").split()
                    fields[5:7] = ["0", "0"]
                    for start in (14, 33):
                        fields[start:start+19] = ["2", "65535", "-1"] + ["0"]*16
                    yield " ".join(fields)

            with patch.object(observe, "records", simulate), patch.object(
                    observe, "send", lambda port, cmd: commands.append(cmd)):
                output = io.StringIO()
                if loss:
                    error = {"status": "missing status", "interval": "interrupted", "timeout": "incomplete"}
                    with self.assertRaisesRegex(SystemExit, error[loss]):
                        observe.load_test(None, "S", 150, output, minutes)
                else:
                    result = observe.load_test(None, "S", 150, output, minutes)
                    self.assertIn("sent 300 received 300", result)
                    self.assertEqual(301, commands.count("?"))  # Includes initial idle check.
                    window = evidence.longest(output.getvalue().splitlines(), "PATH", strict=True)
                    self.assertEqual(intervals + 1, len(window))
                self.assertEqual(["?", "S"], commands[:2])
                self.assertEqual("E", commands[-1])

    def test_logged_events_are_filtered(self):
        events = io.StringIO()
        valid = ["PROBE 3 3 0 3 2", "EV 7 3 1 3 36", record(0, "PATH")]
        port = io.BytesIO(("\n".join(["unfiltered debug", *valid, "unexpected text"])+"\n").encode())
        with patch.object(observe.time, "monotonic", side_effect=[0]*6+[10]):
            self.assertEqual(valid, list(observe.records(port, 5, events)))
        self.assertEqual(valid, events.getvalue().splitlines())

    def test_filter(self):
        for line in ("INTERCOM 0.3.0 AUTO reset=1", "INTERCOM 0.3.0 OFF reset=3",
                     "EV 19 0 1430 1000 0", "EV 20 0 10 23 41"):
            self.assertTrue(observe.STATUS.fullmatch(line))
        for line in ("unknown boot text", "EV 1 2 3 4 5 6", "PROBE 1 2 3 4 5 6",
                     "IC2 unexpected", "STATE 3 NAME: PRIVATE", record(3)+" data"):
            self.assertFalse(observe.RECORD.fullmatch(line) or observe.STATUS.fullmatch(line))
        for invalid in ("C", "R", "PAIR", "S\nICX", "DELETE", ""):
            with self.assertRaises(ValueError):
                observe.send(None, invalid)


class ReconnectTests(unittest.TestCase):
    def simulated(self, fail):
        # The controller still makes progress when one output loses every other packet.
        # Replay that case on the third B reconnection.
        sent = []

        def line(i, epoch, phase, down=None, missing=False):
            fields = record(i, "PATH").split()
            fields[3] = str(epoch)
            fields[5:7] = [str(phase), str(int(phase == 2))]
            for side, offset in enumerate((14, 33)):
                if not phase:
                    fields[offset:offset+19] = [str(int(side != down)*2), "65535", "-1"] + ["0"]*16
                if missing and side == 1:
                    lost = int(fields[offset+5]) // 2
                    fields[offset+10] = str(lost)
                    for j in (8, 9, 11):
                        fields[offset+j] = str(int(fields[offset+j])-lost)
            return " ".join(fields)

        def simulate(port, seconds, events):
            n = sent.count("S")
            command = sent[-1]
            if command == "?":
                yield "PROBE 3 3 0 3 2"
                yield line(0, 0, 0)
            elif command == "S":
                for i in range(4):
                    yield line(n*5+i, n*2-1, 2, missing=fail and n == 7)
            else:
                yield line(n*5+4, n*2, 0, "LM".find(command))

        output = io.StringIO()
        with patch.object(reconnect, "records", simulate), redirect_stdout(output), \
             patch.object(reconnect, "send", lambda port, command: sent.append(command)):
            try:
                reconnect.trial(None)
            finally:
                self.assertEqual(["?", "S"]+["L", "S", "M", "S"]*10+["E"], sent)
        return output.getvalue()

    def test_recovery_rejects_interruption_after_start(self):
        stream = [evidence.parse(record(i, "PATH")) for i in (1, 2, 4, 5, 6, 7)]
        with patch.object(reconnect, "send"), patch.object(reconnect, "samples", return_value=stream):
            with self.assertRaisesRegex(SystemExit, "uninterrupted"):
                reconnect.open_path(None, stream[0].boot, 2)

    def test_recovery_requires_both_transmitters(self):
        self.assertIn("PASS 10+10", self.simulated(False))
        with self.assertRaisesRegex(SystemExit, "transmit failures"):
            self.simulated(True)


class UpdateTests(unittest.TestCase):
    def test_profiles(self):
        for v in ("device", "probe"):
            build = ROOT / ("build-" + v)
            self.assertTrue(flash.protected_image(build, v))
            with self.assertRaisesRegex(SystemExit, "variant"):
                flash.protected_image(build, "device" if v == "probe" else "probe")
        for v in ("device", "probe", "lab"):
            with self.assertRaisesRegex(SystemExit, "variant"):
                flash.protected_image(ROOT / "build-lab", v)

    def test_detect_swapped_lab_image(self):
        with TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "config").mkdir()
            shutil.copyfile(ROOT/"build-device/config/sdkconfig.json", d/"config/sdkconfig.json")
            shutil.copyfile(ROOT/"build-lab/intercom.bin", d/"intercom.bin")
            shutil.copyfile(ROOT/"build-device/intercom.elf", d/"intercom.elf")
            with self.assertRaisesRegex(SystemExit, "ELF mismatch"):
                flash.protected_image(d, "device")
            shutil.copyfile(ROOT/"build-lab/intercom.elf", d/"intercom.elf")
            with self.assertRaisesRegex(SystemExit, "protected application"):
                flash.protected_image(d, "device")
            with (d/"intercom.bin").open("r+b") as f:
                f.write(b"broken")
            with self.assertRaisesRegex(SystemExit, "Corrupt"):
                flash.protected_image(d, "device")

    def test_mismatched_probe_and_device_artifacts(self):
        # Both variants have writable settings and pairing APIs. An intact ELF
        # and binary for the wrong variant must still fail the preflight.
        with TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "config").mkdir()
            for selected, actual in (("probe", "device"), ("device", "probe")):
                with self.subTest(selected=selected):
                    config = Path("config/sdkconfig.json")
                    shutil.copyfile(ROOT / ("build-" + selected) / config, d / config)
                    for file in ("intercom.bin", "intercom.elf"):
                        shutil.copyfile(ROOT / ("build-" + actual) / file, d / file)
                    with self.assertRaisesRegex(SystemExit, "protected application"):
                        flash.protected_image(d, selected)

    def test_wrong_flash_layout(self):
        t = flash.table.PartitionTable
        original = (ROOT / "build-device/partition_table/partition-table.bin").read_bytes()
        flash.verify_layout(original)
        for offset in (12, 64, 80):
            bad = bytearray(original)
            bad[offset] ^= 1
            with self.assertRaises(SystemExit):
                flash.verify_layout(bytes(bad))
        for key, value in (("offset", 0x300000), ("size", 0x13000), ("name", "other"),
                           ("readonly", True), ("encrypted", True)):
            parts = t.from_binary(original)
            setattr(parts[1], key, value)
            with self.assertRaisesRegex(SystemExit, "Layout"):
                flash.verify_layout(parts.to_binary())

    def test_lab_never_opens_port(self):
        with patch.object(flash.subprocess, "run") as rom, patch.object(sys, "argv",
                ["flash.py", "unused", "lab", "--preserved"]), patch("sys.stderr"):
            with self.assertRaises(SystemExit):
                flash.run()
            rom.assert_not_called()

    def simulate_update(self, *, size=b"4MB", count=0, boot=0, fail="", bad_status=b"", bad_table=False):
        original = (ROOT / "build-device/partition_table/partition-table.bin").read_bytes()
        self.commands = []

        def cli(command, capture_output):
            self.assertTrue(capture_output)
            self.assertEqual(command[:7], [sys.executable, "-m", "esptool", "--chip", "esp32",
                                          "--port", "unused"])
            self.commands.append(command[7:])
            if "write_flash" in command:
                self.assertEqual(command[7:], ["--baud", "460800", "--before", "no_reset",
                                 "--after", "hard_reset", "write_flash", "0x10000",
                                 str(ROOT / "build-device/intercom.bin")])
                return CompletedProcess(command, 0, b"private data\nHash of data verified.\n")
            op, *args = command[14:]
            reset = "default_reset" if op == "flash_id" else "no_reset"
            self.assertEqual(command[7:14], ["--connect-attempts", "3", "--before", reset,
                                           "--after", "no_reset", "--no-stub"])
            if op == "flash_id":
                output = b"Detected flash size: " + size
            elif op == "read_mem":
                value = {"0x3ff5a000": count << 20, "0x3ff5a018": boot}[args[0]]
                output = bad_status or f"{args[0]} = 0x{value:08x}".encode()
            else:
                self.assertEqual(op, "read_flash")
                self.assertEqual(args[:-1], ["--flash_size", "4MB", "--no-progress", "0x8000", "0xc00"])
                self.table_path = Path(args[-1])
                self.table_path.write_bytes(original[:128] if bad_table else original)
                output = b""
            return CompletedProcess(command, int(op == fail), b"private data\r\n" + output + b"\r\n")

        stream = io.StringIO()
        with patch.object(flash.subprocess, "run", cli), redirect_stdout(stream), \
                patch.object(sys, "argv", ["flash.py", "unused", "device", "--preserved"]):
            try:
                flash.run()
            finally:
                self.assertNotIn("private data", stream.getvalue())

    def test_update_checks_before_app_only_write(self):
        self.simulate_update()
        self.assertEqual([args[7] for args in self.commands[:-1]],
                         ["flash_id", "read_mem", "read_mem", "read_flash"])
        self.assertIn("write_flash", self.commands[-1])
        self.assertFalse(self.table_path.exists())

    def test_update_stops_when_status_or_layout_unverified(self):
        for options in (dict(size=b"8MB"), dict(count=1), dict(count=0x40), dict(boot=16),
                        dict(boot=32), dict(fail="flash_id"), dict(fail="read_mem"),
                        dict(fail="read_flash"), dict(bad_table=True),
                        dict(bad_status=b"0x3ff5a004 = 0x00000000"),
                        dict(bad_status=b"0x3ff5a000 = 0x0"),
                        dict(bad_status=b"0x3ff5a000 = 0x00000000\n0x3ff5a000 = 0x00000000")):
            with self.subTest(options=options), self.assertRaises(SystemExit):
                self.simulate_update(**options)
            self.assertFalse(any("write_flash" in args for args in self.commands))
