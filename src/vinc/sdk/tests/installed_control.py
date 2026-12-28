"""Reach a relocated C++ App using only the separately relocated SDK client."""

from pathlib import Path
import os
import subprocess
import sys
import tempfile
import time

NAME = "sdk-package-app"


def verify(package: Path, executable: Path) -> None:
    sys.path.insert(0, str(package))
    import vinc_pytools as control

    if Path(control.__file__).resolve().parent != (package / "vinc_pytools").resolve():
        raise AssertionError("The client was not imported from the installed package")
    for filename in ("LICENSE", "NOTICE", "pyproject.toml", "setup.py", "README.md", "VERSION"):
        if not (package / filename).is_file():
            raise AssertionError(f"Missing installation material: {filename}")
    version = (package / "VERSION").read_text(encoding="ascii").strip()

    # Neither a developer's DLL override nor a stale App in the user's
    # profile may satisfy the test. Keep the controller and App together.
    os.environ.pop("VINC_CONTROL_TRANSPORT", None)
    parent = None if os.name == "nt" else "/tmp"
    with tempfile.TemporaryDirectory(dir=parent) as home, tempfile.TemporaryFile() as transcript:
        os.environ.update(HOME=home, TMP=home, TEMP=home)
        with subprocess.Popen([str(executable), "--control", "--shell-port", "0"], cwd=home,
                              stdin=subprocess.PIPE, stdout=transcript, stderr=subprocess.STDOUT) as process:
            try:
                deadline = time.monotonic() + 30
                while True:
                    try:
                        connection = control.connect(NAME)
                        break
                    except control.ControlError as error:
                        if error.reason != "app_unavailable":
                            raise
                        if process.poll() is not None or time.monotonic() >= deadline:
                            raise AssertionError("No announcement from the relocated App")
                        time.sleep(0.05)

                with connection as app:
                    info = app.info()
                    if info["pid"] != str(process.pid):
                        raise AssertionError("Attached to a different App")
                    if info["frameworkVersion"] != version:
                        raise AssertionError(f"SDK tool version {version} differs from the packaged App: {info}")
                    if app.discovery["apiVersion"] != "1.1" or "module.health" not in app.methods:
                        raise AssertionError(app.discovery)
                    if not any(t["name"] == "vincControl" for t in app.types(include_system=True)):
                        raise AssertionError("Missing official Control registration")
                    if app.param.get("vinc.control_enabled")["value"] is not False:
                        raise AssertionError("--control changed the persistent setting")
                    started = app.start("AppSender").wait()
                    if started.state != "succeeded":
                        raise AssertionError(started)
                    sender = app.module("sender")
                    if not sender.ready or sender.mid != started.mid:
                        raise AssertionError(sender)
                    # AppSender does not opt in. Ready alone must never imply a healthy source.
                    report = sender.health()
                    if (sender.info["health"] != "unknown" or report["health"] != "unknown"
                            or not report["ready"] or report["current"] or report["reason"] is not None
                            or report["changedAgoMs"] is not None):
                        raise AssertionError(report)
                    # The other installed Plugin opts in using the public SDK alone.
                    started_reader = app.start("AppReader").wait()
                    if started_reader.state != "succeeded":
                        raise AssertionError(started_reader)
                    reader = app.module("reader")
                    sample = reader.health()
                    if (reader.mid != started_reader.mid or sample["mid"] != reader.mid
                            or reader.info["health"] != "healthy" or not sample["current"]
                            or sample["reason"] != "reader_ready" or sample["changedAgoMs"] is None):
                        raise AssertionError(sample)
                    reply = sender.command("loan").wait()
                    if reply.state != "succeeded" or reply.return_code != 0:
                        raise AssertionError(reply)
                    stopped = sender.stop().wait()
                    if stopped.state != "succeeded" or stopped.mid != sender.mid:
                        raise AssertionError(stopped)
                    history = sender.health()
                    if history["state"] != "stopped" or history["current"] or history["health"] != "unknown":
                        raise AssertionError(history)
                    try:
                        app.shutdown()
                    except control.Unconfirmed:
                        # The service may be stopped before the acknowledgement.
                        # Only the launcher verifies the final exit below.
                        pass
                if process.wait(timeout=30) != 0:
                    raise AssertionError("App did not shut down normally")
                if list(control.discover(timeout=1)):
                    raise AssertionError("Unexpected live announcement after shutdown")
            except BaseException:
                if process.poll() is None:
                    try:
                        process.communicate(input=b"exit\n", timeout=12)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)
                transcript.seek(0)
                print(transcript.read().decode("utf-8", "replace"), file=sys.stderr)
                raise


if __name__ == "__main__":
    verify(Path(sys.argv[1]), Path(sys.argv[2]))
