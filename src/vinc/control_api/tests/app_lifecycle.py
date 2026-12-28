"""Control generation, supervision and startup script isolation on real Apps."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import signal

from app_control import ARGS, MODULE, TYPE, expect_error, live_app, shutdown, success
from control_fixture import check, deployment, running, STOP_SECONDS, use_client, wait_for


def write_stdin(child, payload):
    child.stdin.write(payload)
    child.stdin.flush()


def startup(binary, state):
    # Leave a bounded cancellation window even if the test driver fails.
    contents = "puts {startup output}\nclose [open boot.started w]\n"
    if state == "cancelled":
        contents += """
set until [expr {[clock milliseconds] + 30000}]
while {[clock milliseconds] < $until} {after 10}
error {expected cancellation}
"""
    elif state == "failed":
        contents += "error {deliberate startup failure}\n"
    (binary.parent / "boot.tcl").write_text(contents, encoding="utf-8")


def verify_script(binary, child, app, state):
    wait_for((binary.parent / "boot.started").exists, child, "startup marker")
    if state == "cancelled":
        check(app.info()["startupScript"]["state"] == "running", "expected active script")
        write_stdin(child, b"\x04")  # Ctrl+D cancels the foreground script.

    def result():
        record = app.info()["startupScript"]
        if record["state"] not in ("pending", "running"):
            return record
        return None

    original = wait_for(result, child, f"startup script {state}")
    check(original["state"] == state, original)
    check((original["error"] is None) == (state == "completed"), original)

    # Use a second marker as a barrier. The local Shell can only accept a new
    # script after collecting the previous result. Never inspect human output.
    for marker in ("later", "barrier"):
        script = binary.parent / f"{marker}.tcl"
        contents = f"puts {{{marker} output}}\nclose [open {marker}.done w]\n"
        if marker == "later" and state == "completed":
            contents += "error {deliberate later failure}\n"
        script.write_text(contents, encoding="utf-8")
        marker_path = binary.parent / f"{marker}.done"
        command = f"srun {script.name}\n".encode("ascii")
        if marker == "later":
            write_stdin(child, command)
            wait_for(marker_path.exists, child, marker)
        else:
            # A script can write its file before the Shell collects the outcome.
            # Probe for an idle Shell with an idempotent, marker-only script.
            def barrier():
                if marker_path.exists():
                    return True
                write_stdin(child, command)
                return False

            wait_for(barrier, child, marker)
    check(app.info()["startupScript"] == original, "srun replaced startup record")
    check(app.info()["state"] == "running", "script changed central state")


@contextmanager
def windows_target(binary, pid):
    """Pin the process before submission so PID reuse cannot retarget termination."""
    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.QueryFullProcessImageNameW.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
    kernel.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    terminate = 0x0001
    query = 0x1000
    handle = kernel.OpenProcess(terminate | query, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())

    def stop():
        if not kernel.TerminateProcess(handle, 101):
            raise ctypes.WinError(ctypes.get_last_error())

    try:
        path = ctypes.create_unicode_buffer(32768)
        size = wintypes.DWORD(len(path))
        if not kernel.QueryFullProcessImageNameW(handle, 0, path, ctypes.byref(size)):
            raise ctypes.WinError(ctypes.get_last_error())
        check(binary.samefile(path.value), f"Unexpected host image {path.value}")
        yield stop
    finally:
        kernel.CloseHandle(handle)


@contextmanager
def control_target(binary, child, module):
    info = module.info
    pid = int(info["pid"])
    check(info["type"] == "vincControl" and info["kind"] == "system" and info["name"] == "control", info)
    check(pid > 0 and pid != child.pid and child.poll() is None, info)
    if os.name == "nt":
        with windows_target(binary, pid) as stop:
            yield stop
    elif hasattr(os, "pidfd_open") and hasattr(signal, "pidfd_send_signal"):
        descriptor = os.pidfd_open(pid)
        try:
            check(os.getsid(pid) == child.pid, info)
            check(binary.samefile(f"/proc/{pid}/exe"), info)
            yield lambda: signal.pidfd_send_signal(descriptor, signal.SIGKILL)
        finally:
            os.close(descriptor)
    else:
        def stop():
            check(os.getsid(pid) == child.pid and child.poll() is None, info)
            os.kill(pid, signal.SIGKILL)
        yield stop


def control(app, child):
    return wait_for(lambda: next(app.modules(name="control", include_system=True, state="running"), None),
                    child, "running Control Host")


def restart(binary, app, child):
    from vinc_control.client import _announcement

    original = _announcement(app.name)
    old = control(app, child)
    with control_target(binary, child, old) as terminate:
        submitted = app.start(TYPE, ARGS)
        check(submitted.state in ("accepted", "running"), submitted.result)
        terminate()

    def changed():
        try:
            return _announcement(app.name)["endpoint"] != original["endpoint"]
        except FileNotFoundError:
            return False

    wait_for(changed, child, "replacement Control announcement")
    with live_app(app.name, child) as replacement:
        check(replacement.app_instance_id == app.app_instance_id, "Control restart changed App ID")
        current = control(replacement, child)
        check(current.mid != old.mid, "Host restart reused Control MID")
        expect_error(lambda: replacement._query("module.health", {"mid": old.mid}), "module_not_found")
        check(current.health()["mid"] == current.mid, "health followed the previous Control Host")
        check(current.info["exit"] is None and not current.info["terminationRequested"], current.info)
        check(current.info["failure"] is None, current.info)
        completed = success(replacement.operation(submitted.operation_id))
        module = replacement.module(MODULE)
        check(completed.mid == module.mid, completed.result)
        check(success(replacement.start(TYPE, ARGS, operation_id=submitted.operation_id)).mid == module.mid,
              "operation replay returned a different MID")
        success(module.stop())
        shutdown(replacement, child)


def disabled(binary, name):
    from vinc_control.client import _directory

    binary.parent.joinpath("off.tcl").write_text("close [open off.started w]\n", encoding="utf-8")
    with running(binary, "-S", "off.tcl") as child:
        wait_for((binary.parent / "off.started").exists, child, "startup without Control")
        check(not (_directory() / f"app-{name}.json").exists(), "Control enabled without opt-in")
        write_stdin(child, b"\x03")  # Shutdown even while the script result is pending.
        check(child.wait(timeout=STOP_SECONDS) == 0, "disabled App did not shut down cleanly")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--name", default="open-vinc")
    parser.add_argument("--installed", action="store_true")
    parser.add_argument("--transport", type=Path)
    options = parser.parse_args()
    use_client(options)
    name = options.name
    with deployment(options.app, name) as first:
        startup(first, "completed")
        with running(first, "--control", "-S", "boot.tcl") as child, live_app(name, child) as app:
            verify_script(first, child, app, "completed")
            # Same compiled App, two independent local state roots. The first
            # connection must continue to target its original central process.
            with deployment(options.app, name) as second:
                startup(second, "failed")
                with running(second, "--control", "-S", "boot.tcl") as other, live_app(name, other) as peer:
                    verify_script(second, other, peer, "failed")
                    check(peer.app_instance_id != app.app_instance_id, "identical App IDs")
                    expect_error(lambda: peer._query("app.shutdown", {
                        "operationId": "foreign", "appInstanceId": app.app_instance_id}), "app_instance_changed")
                    restart(second, peer, other)
            check(app.info()["pid"] == str(child.pid), "first connection switched App")
            check(app.info()["state"] == "running", "peer failure affected first App")
            shutdown(app, child)

        (first.parent / "boot.started").unlink()
        (first.parent / "later.done").unlink()
        (first.parent / "barrier.done").unlink()
        startup(first, "cancelled")
        with running(first, "--control", "-S", "boot.tcl") as child, live_app(name, child) as app:
            verify_script(first, child, app, "cancelled")
            shutdown(app, child)
        disabled(first, name)
    print("Control lifecycle: isolated Apps, Host restart, script outcomes and default off verified")


if __name__ == "__main__":
    main()
