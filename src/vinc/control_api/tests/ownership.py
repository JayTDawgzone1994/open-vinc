"""Exercise the same App/Host lock path in fresh processes without touching user state."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(binary: str) -> None:
    # macOS's default per-user temporary directory can be too long for AF_UNIX.
    with tempfile.TemporaryDirectory(dir=None if os.name == "nt" else "/tmp") as home:
        environment = dict(os.environ, HOME=home, TMP=home, TEMP=home)

        def run(mode: str) -> None:
            subprocess.run([binary, mode, "--isolated"], env=environment, check=True, timeout=10)

        state = Path(home) / ("open-vinc-state" if os.name == "nt" else ".open-vinc-state")
        directory = state / "control"
        active = directory / "app-control-alpha.json"
        peer = directory / "app-control-beta.json"
        run("recover")
        if directory.exists():
            raise AssertionError("Disabled Control created a directory")
        run("crash")
        socket = Path(json.loads(active.read_text(encoding="utf-8"))["endpoint"])
        if socket.name not in os.listdir(socket.parent):
            raise AssertionError("The crash fixture left no socket to retire")
        peer.write_text("peer", encoding="utf-8")
        # A stale or edited public record cannot redirect cleanup to a peer.
        active.write_text(json.dumps({"endpoint": str(peer)}), encoding="utf-8")
        run("recover")
        if active.exists() or socket.parent.exists() or peer.read_text(encoding="utf-8") != "peer":
            raise AssertionError("Recovery missed the socket or removed the wrong App's file")
        run("cycle")
        if set(directory.iterdir()) != {peer}:
            raise AssertionError("Normal close left stale App state")


if __name__ == "__main__":
    main(sys.argv[1])
