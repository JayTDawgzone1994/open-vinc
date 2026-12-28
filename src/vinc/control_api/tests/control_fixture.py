"""A fresh, movable test App with private state and ephemeral network ports."""

from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch

START_SECONDS = 30
STOP_SECONDS = 20
POLL_SECONDS = 0.03


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def wait_for(check_ready, child, description):
    until = time.monotonic() + START_SECONDS
    while time.monotonic() < until:
        ready = check_ready()
        if ready:
            return ready
        if child.poll() is not None:
            raise RuntimeError(f"App exited with code {child.returncode} waiting for {description}")
        time.sleep(POLL_SECONDS)
    raise TimeoutError(description)


def use_client(options):
    if not options.installed:
        sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools" / "vinc-pytools"))
    if options.transport:
        os.environ["VINC_CONTROL_TRANSPORT"] = str(options.transport.resolve(strict=True))


@contextmanager
def deployment(source, name):
    check(re.fullmatch(r"[a-z0-9_-]{1,48}", name), "invalid App name")
    source = source.resolve(strict=True)
    # Short state roots keep AF_UNIX paths within the OS limit even when CTest
    # itself runs inside a deeply nested or non-ASCII build tree.
    parent = Path("/tmp")
    if os.name == "nt":
        parent = next((p for p in source.parents if p.name == "build"), None)
    with tempfile.TemporaryDirectory(prefix="vc-", dir=parent) as directory:
        root = Path(directory).resolve()
        app = root / "test app" / source.name
        app.parent.mkdir()
        # Move only the published snapshot, never local extensions, logs or data.
        manifest = source.parent / ".vinc-owned-files"
        snapshot = json.loads(manifest.read_text("utf-8"))
        check(snapshot["version"] == 2 and source.name in snapshot["files"], "Invalid deployment manifest")
        shutil.copy2(manifest, app.parent)
        shutil.copy2(source.parent / ".vinc-app-owner", app.parent)
        for name_in_app, record in snapshot["files"].items():
            relative = Path(name_in_app)
            check(relative.parts and not relative.anchor and ".." not in relative.parts
                  and relative.as_posix() == name_in_app
                  and (name_in_app == source.name or relative.parts[0] == "runtime"),
                  "Invalid deployment manifest path")
            check(re.fullmatch(r"[0-9a-f]{64}", record["sha256"]), "Invalid managed file record")
            item = (source.parent / relative).resolve(strict=True)
            check(item.is_relative_to(source.parent), "Deployment manifest escapes App root")
            destination = app.parent / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(item, destination)

        data = app.parent / "vinc_data" / name
        data.mkdir(parents=True, exist_ok=True)
        (data / "params.toml").write_text(
            "format = 1\n[params.'ui.port']\ndefault = 31411\ntype = 'uint16'\nvalue = 0\n",
            encoding="utf-8")
        env = {"HOME": str(root), "TMP": str(root), "TEMP": str(root)}
        with patch.dict(os.environ, env):
            yield app


def _stop(child):
    if child.poll() is None:
        try:
            child.stdin.write(b"exit\n")
            child.stdin.flush()
            child.wait(timeout=STOP_SECONDS)
        except (OSError, subprocess.TimeoutExpired):
            # Only the process tree created by this test is eligible for cleanup.
            if child.poll() is None:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/PID", str(child.pid), "/T", "/F"],
                                   capture_output=True, timeout=STOP_SECONDS)
                else:
                    os.killpg(child.pid, signal.SIGKILL)
                child.wait(timeout=STOP_SECONDS)
    child.stdin.close()


@contextmanager
def running(app, *args):
    log = app.parent / "acceptance.log"
    with log.open("wb") as output:
        child = subprocess.Popen(
            [str(app), "--shell-port", "0", *args], cwd=app.parent, stdin=subprocess.PIPE,
            stdout=output, stderr=subprocess.STDOUT, start_new_session=os.name != "nt")
        try:
            yield child
        except BaseException:
            # Keep interleaved console output only for failure diagnostics.
            with log.open("rb") as record:
                record.seek(max(0, log.stat().st_size - 8192))
                print(record.read().decode("utf-8", errors="replace"), file=sys.stderr)
            raise
        finally:
            _stop(child)
