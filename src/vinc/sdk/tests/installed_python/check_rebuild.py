"""Check actual compiler and linker outputs, independent of backend log text."""

import json
from pathlib import Path
import sys


def native_outputs(build: Path) -> dict[str, int]:
    # Only the consumer's object files and original binaries count. Deployment
    # can replace copies under "application output" on every successful build.
    objects = [p for p in build.glob("CMakeFiles/*.dir/**/*") if p.suffix in {".o", ".obj"}]
    plugins = [p for p in build.iterdir() if p.suffix in {".so", ".dylib", ".dll"}]
    entry = [p for p in build.glob("PythonApp_generated/*/entry/PythonApp_vinc_entry*")
             if p.suffix in {"", ".exe"}]
    binding = [p for p in build.glob("vinc-python/*/vinc/_native.*") if p.suffix in {".so", ".pyd"}]
    if not objects or not plugins or len(entry) != 1 or len(binding) != 1:
        raise SystemExit(f"Missing native build outputs under {build}")

    return {p.relative_to(build).as_posix(): p.stat().st_mtime_ns
            for p in objects + plugins + entry + binding}


def check(build: Path, expected: str) -> None:
    snapshot = build / "native-output-times.json"
    current = native_outputs(build)
    if expected != "baseline":
        previous = json.loads(snapshot.read_text(encoding="utf-8"))
        if previous.keys() != current.keys():
            raise SystemExit(f"Native output set changed: {sorted(previous.keys() ^ current.keys())}")

        changed = {name for name in current if previous[name] != current[name]}
        peer = {name for name in current if Path(name).stem in {"peer.cpp", "python_peer", "libpython_peer"}}
        if len(peer) != 2:
            raise SystemExit(f"Expected one NativePeer object and one plugin, found {sorted(peer)}")

        print(f"Expected {expected}, changed native outputs: {sorted(changed)}")
        if expected == "schema":
            # Other consumers of the message catalog may also need rebuilding.
            if not peer <= changed or not any(Path(name).name.startswith("_native.") for name in changed):
                raise SystemExit("Schema edit did not rebuild NativePeer and the Python binding")
        elif expected == "peer":
            if changed != peer:
                raise SystemExit("Editing peer.cpp must rebuild only its object and plugin")
        elif expected != "unchanged" or changed:
            raise SystemExit("Unexpected native rebuild")

    snapshot.write_text(json.dumps(current, indent=2, sort_keys=True), encoding="utf-8")


if __name__ == "__main__":
    check(Path(sys.argv[1]), sys.argv[2])
