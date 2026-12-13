import tempfile
import unittest
import wave
from pathlib import Path

import numpy as np

from tools.acoustic import analyze, stimulus


def write_capture(path, frames):
    with wave.open(str(path), "wb") as wav:
        wav.setparams((4, 2, 16000, 0, "NONE", ""))
        wav.writeframes(frames.astype("<i2").tobytes())


class Acoustic(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "capture.wav"

    def test_crossed_routes(self):
        ref = self.path.with_name("source.wav")
        stimulus(ref, 110)
        with wave.open(str(ref), "rb") as wav:
            pcm = np.frombuffer(wav.readframes(wav.getnframes()), dtype="<i2").reshape(-1, 2)
        self.assertLessEqual(np.abs(pcm).max(), 4096)
        rec = np.zeros((len(pcm) + 8000, 4))
        rec[:len(pcm), :2] = pcm
        # Opposite polarities, gain, a late latency change and additive noise.
        split = 100 * 16000
        rec[1960:1960+split, 3] = pcm[:split, 0] * 0.8
        rec[3080+split:3080+len(pcm), 3] = pcm[split:, 0] * 0.8
        rec[2960:2960+len(pcm), 2] = pcm[:, 1] * -0.4
        rec[1960+980*16:1960+1100*16, 3] = 0
        rec[2960+4150*16:2960+4220*16, 2] = 0
        rec[:, 2:] += np.random.default_rng(42).normal(0, 10, rec[:, 2:].shape)
        write_capture(self.path, rec)
        result = analyze(self.path, (2.5, 5))
        ab, ba = result["A->B"], result["B->A"]
        self.assertEqual((ab["matched_seconds"], ba["matched_seconds"]), (110, 110))
        self.assertEqual((ab["median_ms"], ab["p95_ms"]), (120, 190))
        self.assertEqual((ba["median_ms"], ba["p95_ms"]), (180, 180))
        self.assertEqual(ab["low_level_intervals"], [{"at_ms": 1102.5, "length_ms": 120},
                                                    {"at_ms": 100122.5, "length_ms": 70}])
        self.assertEqual(ba["low_level_intervals"], [{"at_ms": 4335, "length_ms": 70}])
        self.assertEqual(ab["longest_low_ms"], 120)
        self.assertFalse(ab["same_side_correlation_seconds"] or ba["same_side_correlation_seconds"])

    def test_long_gap_includes_unmatched_seconds(self):
        rec = np.zeros((88000, 4))
        rec[:, :2] = np.random.default_rng(17).normal(0, 300, (len(rec), 2))
        rec[1600:, 3] = rec[:-1600, 0]
        rec[16000:54400, 3] = 0
        write_capture(self.path, rec)
        ab = analyze(self.path)["A->B"]
        self.assertEqual(ab["unresolved_seconds"], [1, 2])
        self.assertEqual(ab["low_level_window_ms"], [100, 5100])
        self.assertEqual(ab["low_level_intervals"], [{"at_ms": 1000, "length_ms": 2400}])
        self.assertEqual(ab["longest_low_ms"], 2400)

    def test_silence_and_self_return(self):
        rec = np.zeros((40000, 4))
        rec[:, :2] = np.random.default_rng(11).normal(0, 300, (len(rec), 2))
        rec[:, 2] = rec[:, 0]
        write_capture(self.path, rec)
        result = analyze(self.path)
        self.assertEqual(result["B->A"]["same_side_correlation_seconds"], [0, 1])
        for direction in result.values():
            self.assertEqual(direction["unresolved_seconds"], [0, 1])
            self.assertNotIn("raw_median_ms", direction)
            self.assertIsNone(direction["longest_low_ms"])

    def test_requires_four_channels(self):
        stimulus(self.path, 2)
        with self.assertRaises(ValueError):
            analyze(self.path)


if __name__ == "__main__":
    unittest.main()
