"""Run two relocated Apps and validate committed generic images with a typed decoder."""

from contextlib import ExitStack, closing
import os
from pathlib import Path
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile


sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tests/support"))
from app_journal import check_owner, check_retired


INSTANCES = {"RecorderApp": "sdk-recorder-wait", "RecorderOther": "sdk-recorder-other"}
APP_TIMEOUT_SECONDS = 60
RECORD_COUNT = 64


def verify_bag(app, decoder, work):
    bag = app.parent / "recorded" / "recording.sqlite"
    # A Connection context only ends the transaction. Release its file handle
    # before archiving the first generation's directory on Windows.
    with closing(sqlite3.connect(bag.as_uri() + "?mode=ro", uri=True)) as database:
        assert database.execute("PRAGMA user_version").fetchone() == (3,)
        state = database.execute(
            "SELECT completed,received,written,queue_dropped,oversized,bus_lost FROM recording").fetchone()
        assert state == (1, RECORD_COUNT, RECORD_COUNT, 0, 0, 0), state
        topics = database.execute("SELECT name,type,type_known FROM topics").fetchall()
        assert topics == [("sdk/recorder", "RecorderSample", 1)], topics
        rows = database.execute(
            "SELECT publisher,publisher_id,sequence,source_utc_ns,source_monotonic_ns,"
            "receive_monotonic_ns,payload FROM messages ORDER BY id").fetchall()
    assert len(rows) == RECORD_COUNT
    images = work / (app.stem + "-images")
    images.mkdir()
    identities = set()
    for sequence, row in enumerate(rows, 1):
        publisher, identity, count, utc, monotonic, received, payload = row
        assert publisher == "probe" and int(identity) != 0
        identities.add(identity)
        assert int(count) == sequence and int(utc) > 0 and 0 < int(monotonic) <= int(received)
        (images / f"{sequence}.bin").write_bytes(payload)
    assert len(identities) == 1
    result = subprocess.run([str(decoder), str(images)], capture_output=True, text=True, timeout=20)
    (work / (app.stem + "-decode.log")).write_text(result.stdout + result.stderr, encoding="utf-8")
    assert result.returncode == 0 and "INSTALLED_RECORDER_CONTENT_OK" in result.stdout


def configure_ports(apps):
    # Both deployments launch the UI. Reserve distinct loopback ports so its
    # retry policy cannot skew the journal observations or compete with a user.
    with ExitStack() as stack:
        for app in apps:
            reservation = stack.enter_context(socket.socket())
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
            settings = app.parent / "vinc_data" / INSTANCES[app.stem] / "params.toml"
            settings.parent.mkdir(parents=True, exist_ok=True)
            with settings.open("x", encoding="utf-8") as stream:
                stream.write("format = 1\n[params.'ui.port']\ndefault = 31411\ntype = 'uint16'\n"
                             f"value = {port}\n")


def run_pair(work, decoder, apps, home, logs):
    env = dict(os.environ, HOME=str(home), TEMP=str(home), TMP=str(home))
    running = []
    try:
        for app in apps:
            log = (logs / (app.stem + "-run.log")).open("wb")
            process = subprocess.Popen([str(app), "--shell-port", "0"],
                                       cwd=work / "unrelated cwd", env=env, stdout=log, stderr=subprocess.STDOUT,
                                       start_new_session=os.name != "nt")
            running.append((app, process, log))
        for app, process, log in running:
            status = process.wait(timeout=APP_TIMEOUT_SECONDS)
            log.flush()
            output = (logs / (app.stem + "-run.log")).read_text("utf-8", errors="replace")
            assert status == 0, f"{app.stem} PID={process.pid} exit={status}\n{output}"
            assert "[FAIL]" not in output, output
            assert "INSTALLED_RECORDER_FAILED" not in output, output
            assert "INSTALLED_RECORDER_WAIT_OK" in output, output
            assert "All module processes exited" in output, output
            verify_bag(app, decoder, logs)
    finally:
        for _, process, log in running:
            if process.poll() is None:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"],
                                   capture_output=True, timeout=10)
                else:
                    os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=10)
            log.close()
    journals = [check_retired(home, INSTANCES[app.stem]) for app in apps]
    assert len({path.name for path in journals}) == len(apps), journals
    print(f"Verified {RECORD_COUNT} images per App and retired all records in {journals}", flush=True)
    return journals


def main():
    work, decoder, *apps = map(Path, sys.argv[1:])
    assert {app.stem for app in apps} == set(INSTANCES)
    # Windows also uses TEMP for AF_UNIX endpoints. A relocated SDK build
    # path can exceed sun_path before the first Module has even started.
    with tempfile.TemporaryDirectory(prefix="vr") as directory:
        verify_generations(work, decoder, apps, Path(directory))


def verify_generations(work, decoder, apps, home):
    first = work / "first"
    first.mkdir()
    configure_ports(apps)
    previous = run_pair(work, decoder, apps, home, first)
    for app in apps:
        (app.parent / "recorded").rename(first / (app.stem + "-recorded"))

    # The original sharing violation needed a previous generation to recover.
    current = run_pair(work, decoder, apps, home, work)
    for old in previous:
        assert not old.exists() and old.name not in {path.name for path in current}, old
        check_owner(old)
    print("INSTALLED_RECORDER_MULTI_APP_CONTENT_OK")


if __name__ == "__main__":
    main()
