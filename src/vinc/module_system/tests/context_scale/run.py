"""Run standalone SDK Context scale cases. A fresh directory owns each run's gates."""
import argparse
import csv
from itertools import pairwise
import os
from pathlib import Path
import signal
import subprocess
import time

DEADLINE_SECONDS = 320
SPARSE_TOPICS = 10
SPARSE_ROUNDS = 100
WARMUP_SEQUENCE = 1


def launch(app, case, count, workers, mode="", observe=None):
    # Isolate demand runs so the journal snapshot belongs to this central only.
    env = None
    if mode in ("eager", "lazy"):
        env = dict(os.environ, HOME=str(case), TMP=str(case), TEMP=str(case))
    case.mkdir(parents=True)
    script = case / "measure.tcl"
    script.write_text(f"""
set root [file dirname [info script]]
if {{[catch {{
    ContextScale scaleReader {count} {workers} $root {mode}
    ContextScale scaleWriter {count} {workers} $root {mode}
    set until [expr {{[clock milliseconds] + 300000}}]
    while {{![file exists [file join $root scaleReader.done]] ||
            ![file exists [file join $root scaleWriter.done]]}} {{
        if {{[file exists [file join $root failed]] || [clock milliseconds] > $until}} {{
            error "measurement failed"
        }}
        after 50
    }}
    # A failed main can still complete on_stop and write its done marker.
    if {{[file exists [file join $root failed]]}} {{
        error "measurement failed"
    }}
    puts SCALE_OK
}} reason]}} {{
    puts "SCALE_FAILED $reason"
}}
exit
""", encoding="utf-8")
    log = case / "app.log"
    with log.open("wb") as output:
        child = subprocess.Popen([str(app), "--shell-port", "0", "-S", str(script)], cwd=case, env=env,
                                 stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                                 start_new_session=os.name != "nt")
        try:
            deadline = time.monotonic() + DEADLINE_SECONDS
            while observe and child.poll() is None and time.monotonic() < deadline:
                observe(child.pid)
                time.sleep(0.02)
            status = child.wait(timeout=max(0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(child.pid), "/T", "/F"], timeout=15, check=False)
            else:
                os.killpg(child.pid, signal.SIGKILL)
            child.wait(timeout=15)
            raise

    text = log.read_text(encoding="utf-8", errors="replace")
    completed = "SCALE_OK" in text and "All module processes exited" in text
    if status or not completed or "SCALE_FAILED" in text or (case / "failed").exists():
        raise RuntimeError(f"Check {log}")


def timeline(path):
    topics = [{} for _ in range(SPARSE_TOPICS)]
    with path.open(newline="") as stream:
        for row in csv.DictReader(stream):
            topic = int(row["topic"])
            sequence = int(row["sequence"])
            if not 0 <= topic < SPARSE_TOPICS or not 1 <= sequence <= SPARSE_ROUNDS + WARMUP_SEQUENCE:
                raise ValueError(f"Invalid sparse sample in {path}")
            if sequence in topics[topic]:
                raise ValueError(f"Duplicate sparse sample in {path}")
            topics[topic][sequence] = {key: int(value) for key, value in row.items()}
    return topics


def gaps(samples, field):
    # The warm-up crosses a file gate and is not part of the periodic cadence.
    stamps = [samples[key][field] for key in sorted(samples) if key > WARMUP_SEQUENCE]
    return [end - start for start, end in pairwise(stamps)]


def summarize_sparse(case, *, complete):
    writers = timeline(case / "sparse_writer.csv")
    readers = timeline(case / "sparse_reader.csv")
    expected = SPARSE_ROUNDS + WARMUP_SEQUENCE
    with (case / "sparse_stats.csv").open(newline="") as stream:
        stats = list(csv.DictReader(stream))
    if [int(row["topic"]) for row in stats] != list(range(SPARSE_TOPICS)):
        raise ValueError(f"Incomplete sparse snapshot in {case}")

    with (case / "sparse_summary.csv").open("w", newline="") as stream:
        output = csv.writer(stream)
        output.writerow(["topic", "published", "delivered", "last", "lost", "overwrites",
                         "oversized", "sources", "min_send_gap_ns", "max_send_gap_ns",
                         "max_callback_gap_ns", "max_latency_ns"])
        for index, snapshot in enumerate(stats):
            sent = writers[index]
            received = readers[index]
            intervals = gaps(sent, "sent_ns")
            pauses = gaps(received, "arrived_ns")
            latency = [row["arrived_ns"] - row["sent_ns"] for seq, row in received.items()
                       if seq > WARMUP_SEQUENCE]
            output.writerow([index, len(sent), len(received), max(received, default=""),
                             snapshot["lost"], snapshot["overwrites"], snapshot["oversized"],
                             snapshot["sources"], min(intervals, default=""), max(intervals, default=""),
                             max(pauses, default=""), max(latency, default="")])
            if complete:
                matching = len(sent) == len(received) == expected and all(
                    sent[seq]["sent_ns"] == row["sent_ns"] for seq, row in received.items())
                if not matching or int(snapshot["lost"]) or int(snapshot["oversized"]):
                    raise RuntimeError(f"Sparse delivery mismatch on scale/{index} in {case}")


def run_case(app, case, count, workers, sample_stats=False, warm_all=None):
    try:
        launch(app, case, count, workers, "sample" if sample_stats else (warm_all or ""))
    except (RuntimeError, subprocess.TimeoutExpired):
        # A stopped peer may leave only a snapshot. Preserve the primary failure.
        if (case / "sparse").exists():
            try:
                summarize_sparse(case, complete=False)
            except (OSError, KeyError, TypeError, ValueError, csv.Error) as error:
                print(f"Incomplete sparse diagnostics: {error}", flush=True)
        raise

    summarize_sparse(case, complete=True)
    for role in ("scaleReader", "scaleWriter"):
        with (case / f"{role}.csv").open(newline="") as stream:
            rows = {row["phase"]: row for row in csv.DictReader(stream)}
        if role == "scaleReader":
            expected_sparse = SPARSE_TOPICS * SPARSE_ROUNDS
            if int(rows["full"]["samples"]) != 4 * count or int(rows["sparse"]["samples"]) != expected_sparse:
                raise RuntimeError("incomplete delivery")
            if int(rows["overload"]["lost"]) != 248 or int(rows["overload"]["cold_progress"]) != (workers > 1):
                raise RuntimeError("wrong overwrite count or cold progress")
            print(case.name, "full p99 (us)", rows["full"]["p99_us"], "sparse p99 (us)",
                  rows["sparse"]["p99_us"], flush=True)
        if "close" not in rows:
            raise RuntimeError("missing cleanup")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--topics", type=int, nargs="+", default=[1024, 4000])
    parser.add_argument("--workers", type=int, nargs="+", default=[0, 2])
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sample-stats", action="store_true", help="Scan live subscriptions while pumping")
    mode.add_argument("--warm-all", choices=("front", "middle", "tail", "spread"),
                      help="Warm up every Publisher before sparse traffic and place the active subscriptions")
    args = parser.parse_args()
    for count in args.topics:
        for workers in args.workers:
            run_case(args.app.resolve(strict=True), args.output.resolve() / f"t{count}-w{workers}", count, workers,
                     args.sample_stats, args.warm_all)


if __name__ == "__main__":
    main()
