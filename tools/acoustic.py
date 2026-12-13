# /// script
# requires-python = ">=3.12"
# dependencies = ["numpy==2.3.5"]
# ///
"""Offline P3/P5 measurements. No recording, playback or network audio."""
import argparse
import json
from pathlib import Path
import wave

import numpy as np


def stimulus(path, seconds=120):
    """Independent, continuous 500–2800 Hz test signals, left A and right B."""
    rng = np.random.default_rng(20261213)
    rate = 16000
    with path.open("xb") as stream, wave.open(stream, "wb") as wav:
        wav.setparams((2, 2, rate, 0, "NONE", ""))
        for _ in range(seconds):
            spectrum = np.fft.rfft(rng.standard_normal((rate, 2)), axis=0)
            spectrum[:500] = spectrum[2801:] = 0
            pcm = np.fft.irfft(spectrum, axis=0) * 1024
            wav.writeframesraw(pcm.clip(-4096, 4096).astype("<i2").tobytes())


def peak(x, y):
    """Normalized cross-correlation over all nonnegative lags that fit y."""
    n = len(x)
    size = 1 << (len(y) - 1).bit_length()
    x = x - x.mean()
    corr = np.fft.irfft(np.fft.rfft(y, size) * np.fft.rfft(x, size).conj(), size)
    sy = np.r_[0, y.cumsum()]
    syy = np.r_[0, (y * y).cumsum()]
    energy = syy[n:] - syy[:-n] - (sy[n:] - sy[:-n]) ** 2 / n
    scale = np.sqrt(np.maximum(energy, 0) * np.sum(x * x))
    score = np.abs(corr[:len(scale)]) / np.maximum(scale, 1)
    at = int(score.argmax())
    return at, float(score[at])


def gaps(wav, channel, first, end, reference):
    # Read the output continuously, including seconds that lost correlation.
    # Realignments between input windows must not hide or duplicate a gap.
    rate = wav.getframerate()
    step = rate // 100
    wav.setpos(first)
    levels = []
    while end - wav.tell() >= step:
        n = min(rate, (end - wav.tell()) // step * step)
        samples = np.frombuffer(wav.readframes(n), dtype="<i2").reshape(n, 4)
        levels.extend(samples[:, channel].reshape(-1, step).std(axis=1))
    low = np.asarray(levels) < np.median(reference) * 0.1
    edges = np.flatnonzero(np.diff(np.r_[False, low, False]))
    return [{"at_ms": 1000 * first / rate + int(a * 10), "length_ms": int((b - a) * 10)}
            for a, b in edges.reshape(-1, 2)]


def analyze(path, offsets=None):
    """WAV channels on one clock: input A, input B, output A, output B."""
    results = {}
    with wave.open(str(path), "rb") as wav:
        rate = wav.getframerate()
        if wav.getnchannels() != 4 or wav.getsampwidth() != 2 or rate % 100:
            raise ValueError("Expected four-channel PCM16 WAV with whole 10 ms blocks")
        window = rate + rate // 2
        seconds = (wav.getnframes() - rate // 2) // rate
        if seconds < 1:
            raise ValueError("Need at least 1.5 seconds")
        for source, name in enumerate(("A->B", "B->A")):
            delays, levels, uncertain, same_side = [], [], [], []
            first = end = None
            for second in range(seconds):
                wav.setpos(second * rate)
                block = np.frombuffer(wav.readframes(window), dtype="<i2").reshape(-1, 4).astype(float)
                out = block[:, 3 - source]
                lag, score = peak(block[:rate, source], out)
                _, own = peak(block[:rate, 1 - source], out)
                if own >= 0.25:
                    same_side.append(second)
                if score < 0.25 or score - own < 0.10:
                    uncertain.append(second)
                    continue
                if first is None:
                    first = second * rate + lag
                end = (second + 1) * rate + lag
                delays.append(1000 * lag / rate)
                levels.extend(out[lag:lag + rate].reshape(100, -1).std(axis=1))
            loss = gaps(wav, 3 - source, first, end, levels) if delays else []
            result = {
                "matched_seconds": len(delays),
                "unresolved_seconds": uncertain,
                "same_side_correlation_seconds": same_side,
                "low_level_intervals": loss,
                "longest_low_ms": max((event["length_ms"] for event in loss), default=0) if delays else None,
            }
            if delays:
                result["low_level_window_ms"] = [1000 * first / rate, 1000 * end / rate]
                p50 = float(np.median(delays))
                p95 = float(np.percentile(delays, 95, method="inverted_cdf"))
                result.update(raw_median_ms=p50, raw_p95_ms=p95)
                if offsets is not None:
                    offset = offsets[source]
                    result.update(offset_ms=offset, median_ms=p50 - offset, p95_ms=p95 - offset)
            results[name] = result
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    create = sub.add_parser("generate", help="write a two-minute stereo WAV")
    create.add_argument("path", type=Path)
    read = sub.add_parser("analyze", help="analyze a synchronized 4-channel PCM16 WAV")
    read.add_argument("path", type=Path)
    read.add_argument("--offset-ms", nargs=2, type=float, metavar=("AB", "BA"))
    args = parser.parse_args()
    if args.command == "generate":
        stimulus(args.path)
    else:
        print(json.dumps(analyze(args.path, args.offset_ms), indent=2, allow_nan=False))
