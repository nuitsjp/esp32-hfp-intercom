"""Synthetic fixtures for the instrument analysis. No microphone or headset required."""
from array import array
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import acoustic as ac


class AcousticTests(unittest.TestCase):
    def test_partial_bin_and_clipping(self):
        with TemporaryDirectory() as temp:
            # Bytes ff 7f and 00 80 crossing sample boundaries are not clipping.
            pcm = array("h", [0]) * (ac.LENGTH*ac.BIN*2)
            pcm[:3] = array("h", [-256, 127, 128])
            for tail in (0, 32767, -32768):
                file = Path(temp) / f"{tail}.wav"
                ac.write_wave(file, (pcm, array("h", [0, tail])))
                if tail:
                    with self.assertRaisesRegex(ValueError, "Clipped"):
                        ac.envelopes(file, 0)
                else:
                    self.assertEqual(len(ac.envelopes(file, 0)[0]), ac.LENGTH)

    def test_truncated_pcm(self):
        with TemporaryDirectory() as temp:
            file = Path(temp) / "truncated.wav"
            ac.write_wave(file, ac.stimulus())
            with file.open("r+b") as f:
                f.truncate(1024)
            with self.assertRaisesRegex(ValueError, "Truncated"):
                ac.envelopes(file, 0)

    def test_notification_cues_outside_measurement_window(self):
        # Leave the opening cue (210 ms) and the last END cue (112.5 ms)
        # in the lead-in. Neither counts as relayed speech or off-state leakage.
        ref = ac.pattern(0)
        on = [0] * 24 + ref[:-24]
        off = [0] * len(ref)
        on[:42] = [2600] * 42
        off[:23] = [2600] * 23
        result = ac.score((ref, on), (ref, off), 0, 0)
        self.assertEqual(result["samples"], ac.COUNT)
        self.assertEqual(result["median_ms"], 120)
        self.assertEqual(result["gaps_ms"], [])

    def test_stereo_measurement(self):
        with TemporaryDirectory() as temp:
            raw = array("h", b"".join(ac.stimulus()))
            for side in (0, 1):
                reference = raw[side::2]
                output = array("h", [0])*2000 + reference[:-2000]  # 125 ms
                cut = ac.RATE*10 + 2000
                output[cut:cut+1600] = array("h", [0])*1600
                pair = array("h", [0]) * len(raw)
                pair[::2] = reference
                pair[1::2] = output
                file = Path(temp) / f"fixture{side}.wav"
                ac.write_wave(file, (pair,))
                on = ac.envelopes(file, side)
                off = [on[0], [0]*len(on[0])]
                result = ac.score(on, off, side, 5)
                self.assertEqual(result["median_ms"], 120)
                self.assertEqual(result["p95_ms"], 120)
                self.assertGreaterEqual(result["samples"], 119)
                self.assertEqual(result["gaps_ms"], [(9000, 100)])
                with self.assertRaisesRegex(ValueError, "leakage"):
                    ac.score(on, on, side, 5)
                with self.assertRaisesRegex(ValueError, "direction"):
                    ac.score(on, off, 1-side, 5)

    def test_100_ms_gaps_at_different_bin_offsets(self):
        with TemporaryDirectory() as temp:
            raw = array("h", b"".join(ac.stimulus()))
            for side in (0, 1):
                reference = raw[side::2]
                output = array("h", [0])*2000 + reference[:-2000]
                for n in range(10):
                    # Offset the start by 0, 0.5, ..., 4.5 ms relative to a 5 ms bin.
                    cut = ac.RATE*(4+n*5) + 2000 + n*8
                    output[cut:cut+1600] = array("h", [0])*1600
                for second, length in ((55, 50), (58, 150)):
                    cut = ac.RATE*second + 2000
                    output[cut:cut+16*length] = array("h", [0])*(16*length)
                pair = array("h", [0])*len(raw)
                pair[::2], pair[1::2] = reference, output
                file = Path(temp) / f"offsets{side}.wav"
                ac.write_wave(file, (pair,))
                on = ac.envelopes(file, side)
                result = ac.score(on, [on[0], [0]*len(on[0])], side, 5)
                self.assertEqual(result["gaps_ms"][-2:], [(54000, 50), (57000, 150)])
                self.assertEqual(result["longest_ms"], 150)
                self.assertEqual(len(result["review_100ms"]), 10)
                self.assertEqual(result["review_100ms"], result["gaps_ms"][:10])
                self.assertIn(95, [length for _, length in result["review_100ms"]])

    def test_missing_reference_during_stopped_capture(self):
        ref = ac.pattern(0)
        delayed = [0]*24 + ref[:-24]
        for floor in (0, 1):
            stopped = ref.copy()
            stopped[800:4800] = [floor]*4000  # A 20-second reference loss after alignment.
            with self.subTest(floor=floor), self.assertRaisesRegex(ValueError, "Reference signal has a gap"):
                ac.score((ref, delayed), (stopped, [0]*len(ref)), 0, 0)

    def test_percentiles_and_missing_markers(self):
        ref = ac.pattern(0)
        out = [0]*len(ref)
        for i in range(ac.COUNT):
            start = ac.LEAD + i*ac.WINDOW
            lag = 46 if i in range(0, 120, 10) else 26
            out[start+lag:start+lag+ac.WINDOW] = ref[start:start+ac.WINDOW]
        silent = [0]*len(ref)
        result = ac.score((ref, out), (ref, silent), 0, 0)
        self.assertEqual(result["median_ms"], 130)
        self.assertEqual(result["p95_ms"], 230)
        with self.assertRaisesRegex(ValueError, "matched"):
            ac.score((ref, silent), (ref, silent), 0, 0)
