"""Inspect one journal and its named mappings while both actors wait at each barrier."""
import argparse
import csv
import ctypes
import errno
import os
from pathlib import Path
import shutil
import socket
import sys
import time

from run import launch

sys.path.insert(0, str(Path(__file__).resolve().parents[5] / "tests/support"))
from app_journal import check_retired, current_journal

ACTIVE_TOPICS = 142
CYCLES = 2
STEADY_ROUNDS = 4
OBJECTS_PER_TOPIC = 3  # topic counter, ring control and payload
SETTLE_SECONDS = 10
POLL_SECONDS = 0.02


def mapping_exists(name):
    if os.name == "nt":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenFileMappingW.restype = ctypes.c_void_p
        read = 4  # FILE_MAP_READ
        handle = kernel.OpenFileMappingW(read, False, "Local\\ov_" + name)
        if handle:
            kernel.CloseHandle(ctypes.c_void_p(handle))
            return True
        if ctypes.get_last_error() != 2:
            raise ctypes.WinError(ctypes.get_last_error())
        return False

    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.shm_open(("/ov_" + name).encode(), os.O_RDONLY, 0)
    if fd >= 0:
        os.close(fd)
        return True
    if ctypes.get_errno() != errno.ENOENT:
        raise OSError(ctypes.get_errno(), name)
    return False


def central_usage(pid):
    if sys.platform.startswith("linux"):
        root = Path("/proc") / str(pid)
        fields = (root / "stat").read_text().rsplit(")", 1)[1].split()
        cpu = 1000 * (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
        return cpu, int(fields[21]) * os.sysconf("SC_PAGE_SIZE"), len(list((root / "fd").iterdir()))
    if os.name != "nt":
        return "", "", ""

    # PROCESS_MEMORY_COUNTERS has two DWORDs followed by eight SIZE_Ts.
    class Counters(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint32), ("faults", ctypes.c_uint32),
                    ("peak", ctypes.c_size_t), ("working_set", ctypes.c_size_t),
                    ("remaining", ctypes.c_size_t * 6)]

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.restype = ctypes.c_void_p
    query_read = 0x0400 | 0x0010  # PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
    process = ctypes.c_void_p(kernel.OpenProcess(query_read, False, pid))
    if not process:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        memory = Counters()
        handles = ctypes.c_uint32()
        times = [ctypes.c_uint64() for _ in range(4)]
        if not kernel.K32GetProcessMemoryInfo(process, ctypes.byref(memory), ctypes.sizeof(memory)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not kernel.GetProcessHandleCount(process, ctypes.byref(handles)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not kernel.GetProcessTimes(process, *(ctypes.byref(value) for value in times)):
            raise ctypes.WinError(ctypes.get_last_error())
        return (times[2].value + times[3].value) / 10000, memory.working_set, handles.value
    finally:
        kernel.CloseHandle(process)


def measure(app, case, mode, count):
    journal = None
    baseline = set()
    previous = set()
    checked = set()
    failures = []

    def inspect(pid, phase):
        nonlocal journal
        current_epoch = current_journal(case, "context-scale")
        if journal is not None and current_epoch != journal:
            raise RuntimeError(f"Unexpected epoch change at {phase}: {journal} -> {current_epoch}")
        journal = current_epoch
        registered, active, size, pages = map(int, (case / f"{phase}.snapshot").read_text().split())
        expected = 0 if phase in ("baseline", "closed") else count
        allocated = expected
        if mode == "lazy":
            allocated = ACTIVE_TOPICS if phase.startswith("active") else 0
        if registered != expected or active != allocated or bool(size) != bool(active):
            raise RuntimeError(f"{phase}: unexpected catalog {registered}, active {active}, bytes {size}")

        def records():
            return {p.name for p in journal.glob("r*") if p.is_dir()}

        if phase == "baseline":
            baseline.update(records())
        started = time.monotonic()
        while True:
            names = records()
            current = names - baseline
            retired = previous - current
            if (baseline <= names and len(current) == active * OBJECTS_PER_TOPIC
                    and all(mapping_exists(name) for name in current)
                    and not any(mapping_exists(name) for name in retired)):
                break
            if time.monotonic() - started >= SETTLE_SECONDS:
                raise RuntimeError(f"{phase}: {len(current)} records for {active} allocated Topics")
            time.sleep(POLL_SECONDS)

        previous.clear()
        previous.update(current)
        with (case / "central.csv").open("a", newline="") as stream:
            writer = csv.writer(stream)
            if not checked:
                writer.writerow(["phase", "topics", "active", "logical_bytes", "pages", "records",
                                 "cpu_total_ms", "rss_bytes", "handles"])
            writer.writerow([phase, registered, active, size, pages, len(current), *central_usage(pid)])

    def observe(pid):
        if failures:
            return
        for gate in case.glob("*.check"):
            phase = gate.stem
            if phase in checked:
                continue
            try:
                inspect(pid, phase)
                checked.add(phase)
                (case / f"{phase}.checked").touch()
            except Exception as error:
                # Let both actors unwind and let the central perform normal cleanup.
                failures.append(error)
                (case / "failed").touch()
                return

    try:
        launch(app, case, count, 0, mode, observe)
    finally:
        if failures:
            raise failures[0]

    if "[FAIL]" in (case / "app.log").read_text(encoding="utf-8", errors="replace"):
        raise RuntimeError(f"Startup failure in {case}")
    # Check both memory and notification records after all Hosts have exited.
    if len(checked) != 3 + 2 * CYCLES or check_retired(case, "context-scale") != journal:
        raise RuntimeError("Incomplete phase or stale journal")
    for role, prefix, samples in (("scaleReader", "cold", ACTIVE_TOPICS),
                                  ("scaleReader", "delivery", ACTIVE_TOPICS * STEADY_ROUNDS),
                                  ("scaleWriter", "push", ACTIVE_TOPICS * STEADY_ROUNDS)):
        with (case / f"{role}.csv").open(newline="") as stream:
            rows = {row["phase"]: row for row in csv.DictReader(stream)}
        for cycle in range(CYCLES):
            if int(rows[f"{prefix}{cycle}"]["samples"]) != samples:
                raise RuntimeError(f"{role} incomplete {prefix}{cycle}")
    print(f"{case.name} passed", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.app.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True)
    # Never change the source deployment. Keep the service off the default
    # port so an unrelated Vinc does not skew the baseline with UI retries.
    deployed = output / "app"
    shutil.copytree(source.parent, deployed)
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    settings = deployed / "vinc_data" / "context-scale" / "params.toml"
    settings.parent.mkdir(parents=True, exist_ok=True)
    ui = ("format = 1\n[params.'ui.port']\ndefault = 31411\ntype = 'uint16'\n"
          f"value = {port}\n")
    for allocation, topics in (("eager", ACTIVE_TOPICS), ("lazy", ACTIVE_TOPICS), ("lazy", 4000)):
        params = ui
        if topics > ACTIVE_TOPICS:
            calibration = output / f"eager-{ACTIVE_TOPICS}" / "registered.snapshot"
            budget = int(calibration.read_text().split()[2])
            params += ("[params.'vinc.message_bus_max_shared_bytes']\n"
                       f"default = '0'\ntype = 'uint64'\nvalue = '{budget}'\n")
        settings.write_text(params, encoding="utf-8")
        measure(deployed / source.name, output / f"{allocation}-{topics}", allocation, topics)
