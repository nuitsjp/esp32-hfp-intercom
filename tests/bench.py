"""Host benchmarks after tests/host.py and the three builds. No serial access."""
import io
import statistics
import subprocess
import time
import tracemalloc

import host
import inventory
from test_tools import EvidenceTests, ReconnectTests, evidence, flash, observe, record, with_errors


def measure(name, run):
    run()
    times = []
    for _ in range(5):
        start = time.perf_counter()
        run()
        times.append(time.perf_counter() - start)
    tracemalloc.start()
    run()
    peak = tracemalloc.get_traced_memory()[1]
    tracemalloc.stop()
    print(f"{name:18} {statistics.median(times)*1000:8.2f} ms  {peak:10} B Python peak")


def tools():
    rows = [record(i, "PATH") for i in range(2701)]
    setup = []
    for i, handle in enumerate((21, 36)):
        setup.extend([f"EV 8 2 {i} 1 4", f"EV 13 {2-i} 0 2 0", f"EV 6 0 {handle} 2 4",
                      "EV 2 2 3 60 60", f"EV 15 {2-i} 12 2 0", "EV 5 2 2 2 3", f"EV 7 3 {i} 3 {handle}"])
    lines = setup + with_errors(rows)
    run = evidence.longest(lines, "PATH", strict=True)
    assert len(run) == len(rows)
    measure("IC2 filter", lambda: sum(bool(observe.RECORD.fullmatch(s)) for s in rows))
    measure("45 min window", lambda: evidence.longest(lines, "PATH", strict=True))
    measure("probe checks", lambda: evidence.verify_probe(lines, run, "PATH"))
    measure("summary + TSV", lambda: (evidence.summarize(run, "PATH"),
                                      evidence.write_table(io.StringIO(), run, "PATH")))
    measure("load scenarios", EvidenceTests().test_load_checks_each_burst_and_stops)
    measure("20 reconnects", lambda: ReconnectTests().simulated(False))
    for variant in ("device", "probe"):
        build = host.ROOT / ("build-" + variant)
        measure("verify " + variant, lambda: flash.protected_image(build, variant))
    measure("device inputs", lambda: list(inventory.contributors(host.ROOT / "build-device")))


def main():
    api = host.prepare.SDK / host.prepare.BT / "api/include/api"
    host.run("bench", "tests/bench.c", "main/control.c", "main/relay.c",
             flags=["-Wno-unused-parameter", "-idirafter", api])
    for name in ("vectors", "credits", "control", "relay", "path", "hooks", "settings", "radio",
                 "menu_device", "menu_lab", "menu_probe"):
        times = []
        for _ in range(5):
            start = time.perf_counter()
            subprocess.run([host.OUT / (name + ".exe")], check=True, cwd=host.OUT,
                           stdout=subprocess.DEVNULL)
            times.append(time.perf_counter() - start)
        print(f"{name:18} {statistics.median(times)*1000:8.2f} ms including startup")
    tools()


if __name__ == "__main__":
    main()
