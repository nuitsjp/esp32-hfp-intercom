"""Check simulated runs and counterexamples made from invented device lines."""
from pathlib import Path
import re
import unittest

from tools.check_links import check, check_recovery


def fixture():
    lines = ["P0 idf=test"]
    for i, side in enumerate("AB"):
        lines.extend((
            f"CONNECT {side} 02:00:00:00:00:0{i+1}",
            f"SLC {side} up ag={i+1} role=0 features=0",
            f"LINK {side} index={i} handle=012{i} role=0 type=2 air=2 interval=12 rx=60 tx=60 rc=0",
            f"AUDIO {side} up central eSCO CVSD pcm=120",
        ))
    for n in (100, 700):
        lines.append(f"STATUS ms={n*10} radio=on")
        for i, side in enumerate("AB"):
            lines.append(f"STAT {side} slc=1 audio=1 role=0 h=012{i} rx={n} tx={n} done={n} bad=0 "
                         "fail=0 signal=81 gap_ms=8 q=0 peak=120 drop=0 missing=0 waiting=0 purged=0")
    return "\n".join(lines)


class Links(unittest.TestCase):
    def test_single_device(self):
        for side, other in (("A", "B"), ("B", "A")):
            with self.subTest(side=side):
                lines = []
                for line in fixture().splitlines():
                    if line.split()[1] != other:
                        lines.append(line)
                    elif line.startswith("STAT "):
                        lines.append(f"STAT {other} slc=0 audio=0")
                log = "\n".join(lines)
                result = check(log, single=side)
                self.assertIn(f"single {side} samples=2", result)
                self.assertIn("signal=81", result)
                for invalid in (fixture(), log.replace("slc=0", "slc=1"),
                                log.replace("done=700", "done=100"),
                                log.replace("SLC ", "NO_SLC "), log.replace("radio=on", "radio=off")):
                    with self.assertRaises(ValueError):
                        check(invalid, single=side)
                with self.assertRaises(ValueError):
                    check(log)

    def test_intact(self):
        result = check(fixture())
        self.assertIn("paired samples=2", result)
        self.assertIn("6000 ms", result)

    def test_bursts(self):
        log = fixture().replace("bad=0", "bad=25").replace(
            "purged=0", "purged=0 no_data=19 initial_bad=5 longest_bad=14 tone_samples=0 bursts=4 over100=1")
        self.assertIn("max_bad_ms=105.0 bursts=4 over100=1", check(log))
        for broken in ("over100=0", "over100=5"):
            with self.assertRaises(ValueError):
                check(log.replace("over100=1", broken))

    def test_recovery(self):
        lines = fixture().splitlines()
        data = list(lines)
        for i, side in enumerate("AB"*10, 1):
            other = "B" if side == "A" else "A"
            data += [f"AUDIO {side} down", f"SLC {side} down", f"STATUS ms={i*10000} radio=on"]
            for s in "AB":
                row = next(line for line in lines if line.startswith("STAT " + s))
                if s == side:
                    row = f"STAT {s} slc=0 audio=0 role=255"
                else:
                    row = row.replace("=100 ", f"={i*1000} ")
                data.append(row)
            data.append(f"AUDIO {other} down")
            data += [line for line in lines if line.split()[1] == side and line.startswith(("CONNECT ", "SLC "))]
            data += [f"STATUS ms={i*10000+500} radio=on",
                     "STAT A slc=1 audio=0 role=0", "STAT B slc=1 audio=0 role=0"]
            data += [line for line in lines if line.startswith(("LINK ", "AUDIO "))]
            for line in lines[-6:]:
                if line.startswith("STATUS "):
                    line = line.replace("ms=", f"ms={i}")
                elif line.startswith(f"STAT {other} "):
                    line = line.replace("=100 ", f"={i}100 ").replace("=700 ", f"={i}700 ")
                data.append(line)
        log = "\n".join(data)
        self.assertIn("21 dual intervals", check_recovery(log))
        for broken in (log.replace("SLC A down", "", 1), log.replace("done=1100", "done=9000", 1),
                       log.replace("STAT A slc=0 audio=0", "STAT A slc=1 audio=1", 1),
                       log.replace("02:00:00:00:00:01", "02:00:00:00:00:03", 1),
                       log.replace("STAT B slc=1 audio=0", "STAT B slc=0 audio=0", 1),
                       log.replace("AUDIO B down", "AUDIO A down", 1),
                       log.replace("STAT A slc=1 audio=0", "STAT A slc=1 audio=1", 1)):
            with self.assertRaises(ValueError):
                check_recovery(broken)

    def test_device_hour(self):
        start, frames = fixture().split("STATUS ", 1)
        pair = frames.split("STATUS ")[0].splitlines()[1:]
        data = [start.rstrip()]
        for i in range(721):
            data.append(f"STATUS ms={1000 + 5000 * i} radio=on heap=165000 low=158000 largest=110592")
            for line in pair:
                count = 100 + 667 * i
                line = line.replace("=100 ", f"={count} ").replace("bad=0 ", f"bad={40 + i} ")
                data.append(line + " no_data=40 initial_bad=35 longest_bad=2 tone_samples=0")
        result = check("\n".join(data), hour=True)
        self.assertIn("start_ms=262.5 max_bad_ms=15.0", result)
        self.assertIn("rx=480240 bad=720 good=479520", result)
        self.assertIn("heap range=165000..165000", result)
        for invalid in (data[:-3], data[:4] + data[7:],
                        [s.replace("initial_bad=35", "initial_bad=40") for s in data],
                        [s.replace("radio=on heap=165000", "radio=on") for s in data]):
            with self.assertRaises((ValueError, KeyError)):
                check("\n".join(invalid), hour=True)

    def test_reject_bad_evidence(self):
        for old, new in (
            ("radio=on", "radio=off"),
            ("00:02", "00:01"),
            ("ag=2", "ag=1"),
            ("index=1", "index=0"),
            ("handle=0121", "handle=0120"),
            ("role=0 type=2", "role=1 type=2"),
            ("type=2", "type=1"),
            ("air=2", "air=3"),
            ("h=0121", "h=0120"),
            ("done=700 bad=0", "done=700 bad=600"),
            ("done=700", "done=100"),
            ("STAT B", "STAT A"),
            ("STATUS ms=7000", "AUDIO A down\nSTATUS ms=7000"),
            ("STATUS ms=7000", "P0 idf=test\nSTATUS ms=7000"),
        ):
            with self.subTest(change=(old, new)), self.assertRaises(ValueError):
                check(fixture().replace(old, new))

    def test_keep_simulated_runs_separate(self):
        offline = fixture().replace("P0 idf=test", "HOST begin controller=disabled nvs=memory")
        offline += "\nHOST PASS reconnect_A=10 reconnect_B=10 radio=off"
        self.assertIn("OFFLINE", check(offline))
        with self.assertRaises(ValueError):
            check(offline, hour=True)
        with self.assertRaises(ValueError):
            check("SYNTH begin radio=off\n" + fixture())

    def test_full_hour(self):
        log = (Path(__file__).parents[1] / "docs/esp32-host-hour.txt").read_text(encoding="utf-8")
        self.assertIn("paired samples=720", check(log, hour=True))
        for broken in (
            log.replace("HOST 60min PASS radio=off", ""),
            log.replace("PACE minute=13 ", "PACE minute=12 "),
            log.replace("done=480001 ", "done=480000 "),
            log.replace("PACE B->A frames=480000 ", "PACE B->A frames=479999 "),
            re.sub(r"elapsed_us=\d+", "elapsed_us=3599999999", log),
            re.sub(r"STAT A .*rx=480001 .*\nSTAT B .*rx=480000 .*\n", "", log),
        ):
            with self.assertRaises(ValueError):
                check(broken, hour=True)

    def test_display_load(self):
        log = (Path(__file__).parents[1] / "docs/esp32-host-display.txt").read_text(encoding="utf-8")
        self.assertIn("paired samples=12", check(log, display=True))
        for old, new in (
            ("RDDCOLMOD=0x05", "RDDCOLMOD=0x00"),
            ("redraws=120", "redraws=119"),
            ("peak=120", "peak=600"),
            ("missing=120", "missing=240"),
            ("fail=0", "fail=1"),
            ("drop=0", "drop=120"),
            ("purged=0", "purged=1"),
        ):
            with self.subTest(change=(old, new)), self.assertRaises(ValueError):
                check(log.replace(old, new), display=True)


if __name__ == "__main__":
    unittest.main()
