"""Single-App peer service lifecycle. Only loopback is configured for this test."""

from contextlib import contextmanager
from pathlib import Path
import re
import shutil
import socket
import sys
import tempfile

from system_services import (command_output, crash, expect_reply, require, runtime,
                             snapshot, wait_running)


@contextmanager
def launch(executable, log):
    app = runtime.RunningApp(executable, sys.executable, log)
    try:
        app.connect()
        app.wait_log("VINC ready")
        yield app
    finally:
        app.stop()
    require(app.process.returncode == 0, f"Shutdown failed: {log}")
    require("All module processes exited" in log.read_text(encoding="utf-8"), f"Missing cleanup: {log}")


def status(app, name, port):
    # Only accept output generated after this command. An earlier process may
    # have printed the same identity immediately before the simulated crash.
    offset = app.log.stat().st_size
    command_output(app, "network status", f"network running=1 name={name} vid=")
    output = app.log.read_bytes()[offset:].decode("utf-8", errors="replace")
    match = re.search(rf"network running=1 name={name} vid=(\d+) port={port}\b", output)
    require(match and int(match[1]) != 0, f"Unexpected service identity: {output}")
    return int(match[1])


def set_network(app, key, value):
    expect_reply(app, f"param set vinc.network_{key} {value}", "Restart hint:")


def verify(executable, work):
    # Retain the reservation through the first enabled startup. The child
    # must report bind failure, not silently switch to a different listener.
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        port = listener.getsockname()[1]
        name = f"test-{port}"
        with launch(executable, work / "disabled.log") as app:
            expect_reply(app, "network --help", "Usage: network")
            expect_reply(app, "network status", "network disabled")
            help_text = expect_reply(app, "help --verbose", "[System Modules]")
            require("vincNetwork" not in help_text and "  network Running" not in help_text, help_text)
            expect_reply(app, "debug start vincNetwork", "System Module")
            set_network(app, "interface", "127.0.0.1")
            set_network(app, "name", name)
            set_network(app, "port", port)
            set_network(app, "enabled", "true")
            expect_reply(app, "param save", "Parameters saved")
            expect_reply(app, "network status", "network disabled")

        with launch(executable, work / "enabled.log") as app:
            initial = snapshot(app, "network")
            require(initial[0] != "Running", f"Occupied peer port accepted: {initial}")
            listener.close()
            recorder = wait_running(app, "recorder")
            current = wait_running(app, "network", initial[1])
            vid = status(app, name, port)
            for command in ("vincNetwork", f"debug stop {current[1]}", "debug start vincNetwork"):
                expect_reply(app, command, "System Module")
            require(snapshot(app, "network")[:3] == current[:3], "User command changed the supervised process")
            # A supervised restart must not adopt next-start settings.
            set_network(app, "name", "pending-name")
            set_network(app, "enabled", "false")
            crash(app, "network", current)
            recovered = wait_running(app, "network", current[1])
            require(recovered[1] > current[1], "A restarted Host reused its MID")
            require(status(app, name, port) == vid, "App VID changed on network Host restart")
            require(snapshot(app, "recorder")[:3] == recorder[:3], "Recovery affected local services")
            command_output(app, "recorder status", "bag: idle")

    with launch(executable, work / "new-app.log") as app:
        wait_running(app, "network")
        require(status(app, name, port) != vid, "A new App reused the previous VID")
        set_network(app, "enabled", "false")
        expect_reply(app, "param save", "Parameters saved")

    with launch(executable, work / "disabled-again.log") as app:
        expect_reply(app, "network status", "network disabled")
        details = expect_reply(app, "help --verbose", "[System Modules]")
        require(not re.search(r"^  network \w+ MID=", details, re.M), details)
    print("PASS: opt-in/out, port conflict, network protection, recovery, VID lifetime and App shutdown")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="vinc-network-service-") as directory:
        work = Path(directory)
        executable = Path(sys.argv[1]).resolve()
        if "--deployed" not in sys.argv:
            # This catalog has absolute Plugin paths. Copy only the test
            # executable and Tcl assets so no previous run's params are read.
            shutil.copytree(executable.parent / "lib", work / "lib")
            executable = Path(shutil.copy2(executable, work))
        verify(executable, work)
