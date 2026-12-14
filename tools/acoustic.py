"""Generate synthetic stereo inputs and score existing two-channel measurements. No audio I/O."""
import argparse
from array import array
import cmath
from itertools import groupby
import math
from pathlib import Path
import random
import statistics
import wave

RATE = 16000
BIN = 80
BIN_MS = BIN*1000//RATE     # 5 ms
WINDOW = 100                # 500 ms
COUNT = 120
LEAD = 200                  # 1 s of active signal before the first window
LENGTH = LEAD*2 + COUNT*WINDOW
FREQUENCY = (800, 1400)


def pattern(side):
    rng = random.Random(20261214 + side)
    return [level for _ in range(LENGTH//2) for level in [rng.choice((1200, 3600))]*2]


def stimulus():
    levels = [pattern(i) for i in (0, 1)]
    chunks = {}
    for a in (1200, 3600):
        for b in (1200, 3600):
            chunks[a, b] = array("h", (
                round(level * math.sin(math.tau * freq * t / RATE))
                for t in range(BIN) for freq, level in zip(FREQUENCY, (a, b)))).tobytes()
    return b"".join(chunks[a, b] for a, b in zip(*levels))


def write_wave(path, data):
    with path.open("xb") as f, wave.open(f, "wb") as w:
        w.setparams((2, 2, RATE, 0, "NONE", ""))
        w.writeframes(data)


def envelopes(path, side):
    # Synchronous recording, left at the transmitting microphone, right at the far earphone.
    with wave.open(str(path), "rb") as f:
        if (f.getframerate(), f.getnchannels(), f.getsampwidth(), f.getcomptype()) != (RATE, 2, 2, "NONE"):
            raise ValueError("Expected stereo 16-bit PCM at 16000 Hz")
        if not LENGTH*BIN <= f.getnframes() <= 70*RATE:
            raise ValueError("Capture the full 62 s stimulus in a 62..70 s recording")
        data = array("h", f.readframes(f.getnframes()))
    if max(data) == 32767 or min(data) == -32768:
        raise ValueError("Clipped input")
    weights = [cmath.exp(-1j * math.tau * FREQUENCY[side] * t / RATE) for t in range(BIN)]
    return [[abs(sum(x*w for x, w in zip(data[i+ch:i+2*BIN:2], weights)))
             for i in range(0, len(data) - 2*BIN + 1, 2*BIN)] for ch in (0, 1)]


def peak(ref, data, first, last):
    n = len(ref)
    mean = sum(ref) / n
    x = [v-mean for v in ref]
    power = sum(v*v for v in x)
    best = (-1, first)
    for pos in range(first, last+1):
        y = data[pos:pos+n]
        d = (sum(v*v for v in y) - sum(y)**2 / n) * power
        if d > 0:
            corr = sum(a*b for a, b in zip(x, y)) / math.sqrt(d)
            if corr > best[0]:
                best = (corr, pos)
    return best


def align(pair, side):
    ref, out = pair
    quality, index = peak(pattern(side)[:600], ref, 0, min(len(ref)-LENGTH, 800))
    if quality < 0.65:
        raise ValueError("Reference signal missing or wrong direction")
    start = index + LEAD
    stop = start + WINDOW*COUNT
    # A long cable dropout in the measurement window must not lower its own threshold.
    reference_level = sorted(ref[index:index+600])[150]
    if reference_level <= 0 or min(ref[start:stop]) < 0.2 * reference_level:
        raise ValueError("Reference signal has a gap")
    return ref, out, start, stop


def score(on, off, side, offset_ms):
    if not math.isfinite(offset_ms) or abs(offset_ms) > 100:
        raise ValueError("Check differential instrument calibration")
    ref, output, start, stop = align(on, side)
    off_ref, off_out, first, last = align(off, side)
    delays, missed, positions = [], [], []
    for window in range(COUNT):
        i = start + window*WINDOW
        corr, j = peak(ref[i:i+WINDOW], output, i-20, i+120)
        if corr < 0.65:
            missed.append(window+1)
            continue
        delay = (j-i)*BIN_MS - offset_ms
        if delay < 0:
            raise ValueError("Negative delay, check the reference and calibration")
        positions.append(j-i)
        delays.append(delay)
    if len(delays) < 100:
        raise ValueError(f"Only {len(delays)} of {COUNT} matched windows")
    shift = round(statistics.median(positions))
    segment = output[start+shift:stop+shift]
    threshold = 0.2 * sorted(segment)[len(segment)//4]
    noise = sorted(off_out[first:last])[math.ceil(0.99*(last-first))-1]
    # Reject an audible/control path or high background with the relay stopped.
    if threshold <= 0 or noise * statistics.median(ref[start:stop]) >= threshold * statistics.median(off_ref[first:last]):
        raise ValueError("Off-state leakage or noise too high for a dropout test")
    gaps, pos = [], 0
    for absent, group in groupby(segment, key=lambda v: v < threshold):
        n = sum(1 for _ in group)
        if absent:
            gaps.append((pos*BIN_MS, n*BIN_MS))
        pos += n
    # Both edge bins can contain a mix of signal and silence. Retain measured
    # lengths and flag borderline gaps for waveform review, never round them up.
    review = [(p, n) for p, n in gaps if abs(n-100) <= 2*BIN_MS]
    return dict(samples=len(delays), offset_ms=offset_ms, median_ms=statistics.median(delays),
                p95_ms=sorted(delays)[math.ceil(0.95*len(delays))-1], missed_windows=missed,
                gaps_ms=gaps, longest_ms=max((n for _, n in gaps), default=0), review_100ms=review)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    cmd = parser.add_subparsers(dest="action", required=True)
    gen = cmd.add_parser("generate")
    gen.add_argument("output", type=Path)
    measure = cmd.add_parser("measure")
    measure.add_argument("direction", choices=("AB", "BA"))
    measure.add_argument("on", type=Path)
    measure.add_argument("off", type=Path)
    measure.add_argument("--offset-ms", type=float, required=True)
    args = parser.parse_args()
    if args.action == "generate":
        write_wave(args.output, stimulus())
    else:
        channel = int(args.direction == "BA")
        print(args.direction, score(envelopes(args.on, channel), envelopes(args.off, channel),
                                    channel, args.offset_ms))
