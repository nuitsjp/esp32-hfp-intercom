"""Generate synthetic stereo inputs and score existing two-channel measurements. No audio I/O."""
import argparse
from array import array
import cmath
from itertools import batched, groupby
import math
from pathlib import Path
import random
import re
import statistics
import struct
import wave

RATE = 16000
BIN = 80
BIN_MS = BIN*1000//RATE     # 5 ms
WINDOW = 100                # 500 ms
COUNT = 120
LEAD = 200                  # 1 s of active signal before the first window
LENGTH = LEAD*2 + COUNT*WINDOW
FREQUENCY = (800, 1400)


def levels(side, length=LENGTH):
    rng = random.Random(20261214 + side)
    return (rng.choice((1200, 3600)) for _ in range(length//2))


def pattern(side, length=LENGTH):
    return [value for level in levels(side, length) for value in (level, level)]


def stimulus():
    chunks = {}
    for a in (1200, 3600):
        for b in (1200, 3600):
            chunks[a, b] = array("h", (
                round(level * math.sin(math.tau * freq * t / RATE))
                for t in range(BIN) for freq, level in zip(FREQUENCY, (a, b)))).tobytes()*2
    for block in batched(zip(levels(0), levels(1)), 128):
        yield b"".join(chunks[key] for key in block)


def write_wave(path, blocks):
    with path.open("xb") as f, wave.open(f, "wb") as w:
        w.setparams((2, 2, RATE, 0, "NONE", ""))
        for block in blocks:
            w.writeframesraw(block)


def envelopes(path, side):
    # Synchronous recording, left at the transmitting microphone, right at the far earphone.
    weights = [cmath.exp(-1j * math.tau * FREQUENCY[side] * t / RATE) for t in range(BIN)]
    real = tuple(w.real for w in weights)
    imag = tuple(w.imag for w in weights)
    result = [array("d"), array("d")]
    with wave.open(str(path), "rb") as f:
        if (f.getframerate(), f.getnchannels(), f.getsampwidth(), f.getcomptype()) != (RATE, 2, 2, "NONE"):
            raise ValueError("Expected stereo 16-bit PCM at 16000 Hz")
        if not LENGTH*BIN <= f.getnframes() <= 70*RATE:
            raise ValueError("Capture the full 62 s stimulus in a 62..70 s recording")
        for start in range(0, f.getnframes(), 128*BIN):
            frames = min(128*BIN, f.getnframes() - start)
            data = f.readframes(frames)
            if len(data) != frames*4:
                raise ValueError("Truncated recording")
            # Only aligned matches are 16-bit extrema. Check the partial last bin too.
            for limit in (b"\xff\x7f", b"\x00\x80"):
                if any(match.start()%2 == 0 for match in re.finditer(limit, data)):
                    raise ValueError("Clipped input")
            for row in struct.iter_unpack(f"={2*BIN}h", data[:frames//BIN*BIN*4]):
                for ch, values in enumerate(result):
                    x = row[ch::2]
                    values.append(math.hypot(math.sumprod(x, real), math.sumprod(x, imag)))
    # Subsequent slices (including the 60 s measurement interval) share storage.
    return [memoryview(values) for values in result]


def peak(ref, data, first, last):
    n = len(ref)
    mean = sum(ref) / n
    x = [v-mean for v in ref]
    power = math.sumprod(x, x)
    best = (-1, first)
    # Box each value once for the overlapping correlation windows.
    samples = list(data[first:last+n])
    for pos in range(first, last+1):
        y = samples[pos-first:pos-first+n]
        d = (math.sumprod(y, y) - sum(y)**2 / n) * power
        if d > 0:
            corr = math.sumprod(x, y) / math.sqrt(d)
            if corr > best[0]:
                best = (corr, pos)
    return best


def align(pair, side):
    ref, out = pair
    quality, index = peak(pattern(side, 600), ref, 0, min(len(ref)-LENGTH, 800))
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
