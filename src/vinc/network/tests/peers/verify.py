"""Verify a relocated C++ SDK consumer on loopback, including a real Host crash."""
from contextlib import ExitStack
from pathlib import Path
import os
import re
import shutil
import socket
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[5] / 'apps/vinc/tests'))
from network_service import launch, set_network, status
from system_services import command_output, crash, expect_reply, require, wait_running


def logs(app):
    return app.log.read_text(encoding="utf-8", errors="replace")


def check(app, action, pattern, timeout=15):
    offset = len(logs(app))
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        reply = app.command(action)
        time.sleep(0.08)
        text = logs(app)[offset:]
        if re.search(pattern, text):
            return text
    raise RuntimeError(f"{action} expected {pattern}, reply {reply}, log {logs(app)[-1800:]}")


def probe(app, action):
    command_output(app, "probe " + action, "PROBE ok " + action.split()[0])


def deliver(sender, receiver, marker, value, sender_node="probe"):
    offset = len(logs(receiver))
    deadline = time.monotonic() + 20
    expected = f"PROBE {marker} {sender_node} {value} "
    while time.monotonic() < deadline:
        sender.command(f"{sender_node} send {value}")
        time.sleep(0.1)
        if expected in logs(receiver)[offset:]:
            return

    for app in (sender, receiver):
        for command in ("network status", "network peers", "network stats"):
            app.command(command)
        time.sleep(0.25)
        print(logs(app)[-1800:])
    raise RuntimeError(f"Missing {expected}")


def prepare(root, work):
    programs = []
    with ExitStack() as stack:
        for name in ("East", "West", "North"):
            app_name = f"Probe{name}"
            folder = work / app_name
            shutil.copytree(root / app_name / sys.argv[2], folder)
            program = folder / (app_name + (".exe" if os.name == "nt" else ""))
            sock = stack.enter_context(socket.socket())
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
            peer = f"peer-{port}"
            with launch(program, work / f"setup-{name}.log") as app:
                expect_reply(app, "network status", "network disabled")
                for key, value in [("name", peer), ("interface", "127.0.0.1"),
                                   ("port", port), ("enabled", "true")]:
                    set_network(app, key, value)
                if name == "West":
                    _, east_name, east_port = programs[0]
                    set_network(app, "peers", f"{east_name}=127.0.0.1:{east_port}")
                expect_reply(app, "param save", "Parameters saved")
            programs.append((program, peer, port))
    return programs


def start(stack, item, log):
    program, name, port = item
    app = stack.enter_context(launch(program, log))
    wait_running(app, "network")
    status(app, name, port)
    app.command("PeerProbe")
    probe(app, "count")
    return app


def verify(root, work):
    east, west, north = prepare(root, work)
    address = f"@{east[1]}/camera/image"
    with ExitStack() as stack:
        receiver = start(stack, west, work / "west.log")
        check(receiver, "network peers", rf"{east[1]} discovered manual=127\.0\.0\.1:{east[2]}\b")
        probe(receiver, f"sub first {address}")
        probe(receiver, f"sub other {address}")
        check(receiver, "network stats", "waiting for peer")
        check(receiver, "probe last first", "No published", 5)
        probe(receiver, "source camera/image")

        source = start(stack, east, work / "east.log")
        command_output(receiver, f"network connect {east[1]} 127.0.0.1 {east[2]}", "manual endpoint")
        check(receiver, "network stats", "waiting for publisher")
        probe(source, "mismatch camera/image")
        check(receiver, "network stats", "schema mismatch")
        probe(source, "clear")
        probe(source, "source camera/image")
        deliver(source, receiver, f"first {address}", 101)
        check(receiver, "probe last other", rf"last {address} probe 101 source=[1-9]\d* utc=[1-9]\d* local=[1-9]")
        check(receiver, f"network topics {east[1]}", "camera/image hash=.*type=Reading")
        probe(receiver, "drop first")
        deliver(source, receiver, f"other {address}", 102)
        check(receiver, "network stats", r"total\[completed=[1-9]")
        check(source, "network peers", r"tx=1")
        print("PASS: subscribe before startup, schema change, shared stream and metadata", flush=True)

        north_lifetime = stack.enter_context(ExitStack())
        third = start(north_lifetime, north, work / "north.log")
        # North has no manual endpoints. Its candidate must use the announced
        # service port, regardless of the UDP port used to send the beacon.
        vid = status(source, east[1], east[2])
        check(third, "network peers", rf"{east[1]} discovered vid={vid} at 127\.0\.0\.1:{east[2]}\b")
        probe(third, "source camera/image")
        for app, key, target in [(third, "fromEast", east), (receiver, "fromNorth", north),
                                 (source, "fromWest", west)]:
            probe(app, f"sub {key} @{target[1]}/camera/image")
        deliver(source, third, f"fromEast {address}", 103)
        print("PASS: automatic discovery and delivery on the announced TCP port", flush=True)
        deliver(third, receiver, f"fromNorth @{north[1]}/camera/image", 201)
        deliver(receiver, source, f"fromWest @{west[1]}/camera/image", 301)
        for app in (source, receiver, third):
            check(app, "network status", "connections=2")

        source.command("PeerProbe second")
        command_output(source, "second source camera/image", "PROBE ok source")
        deliver(source, receiver, f"other {address}", 104, "second")
        command_output(source, "second clear", "PROBE ok clear")
        probe(third, "drop fromEast")
        probe(receiver, "drop other")
        check(source, "probe send 105", "sent=0")
        check(receiver, "probe held", "held .* second 104")
        probe(receiver, f"sub renewed {address}")
        check(receiver, "probe last renewed", "No published")
        deliver(source, receiver, f"renewed {address}", 106)
        print("PASS: three Apps, same names, two Publishers, final unsubscribe, Lazy retirement", flush=True)

        old = wait_running(receiver, "network")
        crash(receiver, "network", old)
        wait_running(receiver, "network", old[1])
        deliver(source, receiver, f"renewed {address}", 107)
        check(receiver, "probe held", "held .* probe 107")
        print("PASS: supervised restart reattached active demand", flush=True)

        # Give a separate central process the same network name. An existing
        # session must not be replaced, even with a persistent manual address.
        vid = status(source, east[1], east[2])
        set_network(third, "name", east[1])
        expect_reply(third, "param save", "Parameters saved")
        north_lifetime.close()
        duplicate = start(stack, (north[0], east[1], north[2]), work / "duplicate.log")
        require(status(duplicate, east[1], north[2]) != vid, "Duplicate VID")
        probe(duplicate, "source camera/image")
        check(receiver, "network peers", rf"{east[1]} conflict")
        check(receiver, "network peers", rf"{east[1]} connected vid={vid}\b")
        check(receiver, "network stats", "name conflict")
        deliver(source, receiver, f"renewed {address}", 108)
        check(duplicate, "probe send 109", "sent=0")
        print("PASS: saved peer, same-name conflict, established VID retained", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="vinc-peers-") as directory:
        try:
            verify(Path(sys.argv[1]).resolve(), Path(directory))
        except Exception:
            for log in Path(directory).glob("*.log"):
                print(log.name, log.read_text(encoding="utf-8", errors="replace")[-1000:])
            raise
    print("PASS: all three Apps exited cleanly")
