"""Time 64 s synthetic recordings. Pass an older acoustic.py for paired timings."""
import argparse
from array import array
from pathlib import Path
import runpy
import statistics
import sys
from tempfile import TemporaryDirectory
from time import perf_counter
import tracemalloc
from types import SimpleNamespace
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import acoustic as ac


def benchmark(versions, label, run):
    times = {name: [] for name in versions}
    for i in range(10):
        # Alternate order under changing host load. Discard the first pair.
        for name in (reversed(versions) if i%2 else versions):
            start = perf_counter()
            run(versions[name])
            if i:
                times[name].append(perf_counter() - start)
    for name, impl in versions.items():
        tracemalloc.start()
        run(impl)
        peak = tracemalloc.get_traced_memory()[1]
        tracemalloc.stop()
        print(f"{name:6} {label:12} {statistics.median(times[name])*1000:8.2f} ms  {peak:9} B peak")


def measure(impl, on, off, side):
    result = impl.score(impl.envelopes(on, side), impl.envelopes(off, side), side, 5)
    assert result["median_ms"] == result["p95_ms"] == 120
    assert result["gaps_ms"] == [(9000, 100)]


def write_fixture(path, pair):
    with wave.open(str(path), "wb") as f:
        f.setparams((2, 2, ac.RATE, 0, "NONE", ""))
        f.writeframes(pair)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", nargs="?")
    args = parser.parse_args()
    versions = {}
    if args.baseline:
        versions["before"] = SimpleNamespace(**runpy.run_path(args.baseline))
    versions["after"] = ac
    with TemporaryDirectory() as temp:
        signal = Path(temp) / "signals.wav"

        def generate(impl):
            signal.unlink(missing_ok=True)
            impl.write_wave(signal, impl.stimulus())

        benchmark(versions, "generate", generate)
        with wave.open(str(signal), "rb") as f:
            raw = array("h", f.readframes(f.getnframes()))
        for side, name in enumerate(("AB", "BA")):
            on = Path(temp) / f"{name}-on.wav"
            off = Path(temp) / f"{name}-off.wav"
            pad = array("h", [0]) * ac.RATE
            ref = pad + raw[side::2] + pad
            pair = array("h", [0]) * (2*len(ref))
            pair[::2] = ref
            write_fixture(off, pair)
            pair[4001::2] = ref[:-2000]  # 125 ms delay
            cut = 2*(11*ac.RATE + 2000) + 1
            pair[cut:cut+3200:2] = array("h", [0])*1600  # 100 ms gap
            write_fixture(on, pair)
            benchmark(versions, name + " measure", lambda impl: measure(impl, on, off, side))


if __name__ == "__main__":
    main()
