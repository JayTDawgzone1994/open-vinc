"""Compare a common Tcl workload across a baseline, disabled, idle and queried App."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
from pathlib import Path
import platform
import re
import sys
import threading
import time

from control_fixture import check, deployment, running, STOP_SECONDS, use_client, wait_for

# Same read-only measurements as the existing Context scale fixture. This
# script runs from a checkout. The controller by itself needs no test helpers.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "module_system/tests/context_scale"))
from demand import central_usage

# Each process reports the same milestones using closed files. Sample only
# within Tcl, so Python scheduling and the gate polling period aren't timed
# as commands. Control traffic comes from a separate independent connection.
SCRIPT = r"""
set root [file dirname [info script]]
proc gate {name} {
    global root
    close [open [file join $root $name.ready] w]
    set deadline [expr {[clock milliseconds]+45000}]
    while {![file exists [file join $root $name.go]]} {
        if {[clock milliseconds] > $deadline} {
            error "gate $name timed out"
        }
        after 2
    }
}
if {[catch {
    puts [help --verbose]
    flush stdout
    gate boot
    messageBusExample --name probePub pub bench/frames
    messageBusExample --name probeSub sub bench/frames
    for {set i 0} {$i < 10} {incr i} {
        probePub push 0
        probeSub last
    }
    gate ready
    set records {}
    for {set i 1} {$i <= SAMPLE_COUNT} {incr i} {
        set start [clock microseconds]
        probePub stats
        set publish [clock microseconds]
        probePub push $i
        probeSub last
        set stop [clock microseconds]
        lappend records "[expr {$publish-$start}] [expr {$stop-$publish}]"
    }
    set out [open [file join $root samples.txt] w]
    puts $out [join $records \n]
    close $out
    gate finish
} diagnostic]} {
    puts "COST_FAILED $diagnostic"
}
exit
"""


def distribution(samples):
    ordered = sorted(samples)
    check(ordered[0] >= 0, "non-monotonic Tcl clock")
    return {key: ordered[math.ceil(fraction * len(samples)) - 1]
            for key, fraction in (("p50", 0.5), ("p99", 0.99))}


def load_queries(name, stop, ready):
    from vinc_control import connect

    count = 0
    elapsed = []
    with connect(name) as client:
        while not stop.is_set():
            begin = time.perf_counter_ns()
            client.info()
            list(client.modules())
            client.topic("bench/frames").stats()
            if len(elapsed) < 4096:
                elapsed.append((time.perf_counter_ns() - begin) // 1000)
            count += 3
            ready.set()
    return count, distribution(elapsed)


def benchmark(options, app, mode):
    enabled = mode in ("idle", "query")
    script = app.parent / "probe.tcl"
    script.write_text(SCRIPT.replace("SAMPLE_COUNT", str(options.samples)), encoding="utf-8")
    args = ["--control"] if enabled else []
    args.extend(["-S", str(script)])
    files = [path for path in app.parent.rglob("*") if path.is_file() and path != script]
    result = {"mode": mode, "system": platform.platform(), "samples": options.samples,
              "files": len(files), "deployedBytes": sum(p.stat().st_size for p in files),
              "centralBytes": app.stat().st_size}

    def wait(gate):
        wait_for((app.parent / f"{gate}.ready").is_file, process, f"Tcl {gate}")

    def release(gate):
        (app.parent / f"{gate}.go").touch()

    def log():
        return (app.parent / "acceptance.log").read_text(encoding="utf-8", errors="replace")

    start = time.perf_counter()
    with running(app, *args) as process:
        wait("boot")
        result["startupMs"] = round((time.perf_counter() - start) * 1000, 2)
        check("[FAIL]" not in log(), "failed startup step")
        release("boot")
        wait("ready")
        pids = {"central": process.pid}
        if enabled:
            from vinc_control import connect
            with connect(options.name) as client:
                system = next(client.modules(include_system=True, name="control"))
                check(system.ready, "Controller not running")
                pids["control"] = int(system.info["pid"])

        stop = threading.Event()
        started = threading.Event()
        with ThreadPoolExecutor(max_workers=1) as executor:
            try:
                if mode == "query":
                    work = executor.submit(load_queries, options.name, stop, started)
                    if not started.wait(10):
                        work.result(timeout=1)
                        raise TimeoutError("no concurrent queries")
                before = {name: central_usage(pid) for name, pid in pids.items()}
                first = time.perf_counter()
                time.sleep(options.seconds)
                after = {name: central_usage(pid) for name, pid in pids.items()}
                duration = time.perf_counter() - first
                release("ready")
                wait("finish")
                final = {name: central_usage(pid) for name, pid in pids.items()}
            finally:
                stop.set()
        if mode == "query":
            count, latency = work.result()
            result.update(controlRequests=count, threeQueryUs=latency)

        for name in pids:
            usage = [before[name], after[name], final[name]]
            cpu = None
            if usage[0][0] != "":
                cpu = round((usage[1][0] - usage[0][0]) / (10 * duration), 2)
            result[name] = {"cpuPercentOneCore": cpu, "rssBytes": [u[1] for u in usage],
                            "handlesOrFD": [u[2] for u in usage]}
        stop_begin = time.perf_counter()
        release("finish")
        check(process.wait(timeout=STOP_SECONDS) == 0, "App did not shut down normally")
        result["shutdownMs"] = round((time.perf_counter() - stop_begin) * 1000, 2)
        lines = (app.parent / "samples.txt").read_text("utf-8").splitlines()
        check(len(lines) == options.samples, "wrong sample count")
        commands, transfers = zip(*(map(int, row.split()) for row in lines))
        result["commandUs"] = distribution(commands)
        result["pushAndLastUs"] = distribution(transfers)
        seen = [int(n) for n in re.findall(r"\[probeSub\] value=(\d+) publisher=probePub", log())]
        check(seen == [0] * 10 + list(range(1, options.samples + 1)), f"last value mismatch, observed {len(seen)}")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--name", default="open-vinc")
    parser.add_argument("--transport", type=Path)
    parser.add_argument("--installed", action="store_true")
    parser.add_argument("--mode", choices=("baseline", "off", "idle", "query"), required=True)
    parser.add_argument("--samples", type=int, default=200)
    parser.add_argument("--seconds", type=float, default=2)
    options = parser.parse_args()
    check(0 < options.samples <= 10000 and 0 < options.seconds < 30, "invalid workload")
    use_client(options)
    with deployment(options.app, options.name) as app:
        result = benchmark(options, app, options.mode)
    print(json.dumps(result))


if __name__ == "__main__":
    main()
