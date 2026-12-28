"""Exercise the installed layout, discovery, interpreter choice and real Shell."""
from pathlib import Path
import os
import shutil
import signal
import subprocess
import sys
import tempfile

TIMEOUT_SECONDS = 30
CLEANUP_TIMEOUT_SECONDS = 10


def use_default_windows_error_mode():
    if os.name != "nt":
        return

    import ctypes
    from ctypes import wintypes

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.SetErrorMode.argtypes = [wintypes.UINT]
    kernel.SetErrorMode.restype = wintypes.UINT
    # The App inherits mode 0 so the malformed interpreter fixture exercises
    # OSAL's production launch scope, not dialog suppression by the test runner.
    kernel.SetErrorMode(0)


def run(executable, script, cwd, python=None, environment=None):
    command = [str(executable), "--shell-port", "0"]
    if python is not None:
        command += ["--python", str(python)]
    command += ["-S", str(script)]
    with subprocess.Popen(command, cwd=cwd, env=environment, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, start_new_session=os.name != "nt") as process:
        try:
            output, _ = process.communicate(timeout=TIMEOUT_SECONDS)
        except subprocess.TimeoutExpired as error:
            # Only this test's App/process group is owned by this cleanup path.
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"],
                               capture_output=True, timeout=CLEANUP_TIMEOUT_SECONDS)
            else:
                os.killpg(process.pid, signal.SIGKILL)
            process.kill()
            output, _ = process.communicate(timeout=CLEANUP_TIMEOUT_SECONDS)
            captured = output.decode("utf-8", errors="replace")
            raise AssertionError("Central did not finish within the test deadline:\n" + captured) from error
    text = output.decode("utf-8", errors="replace")
    if process.returncode != 0:
        raise AssertionError(text)
    assert "CENTRAL_STILL_ALIVE" in text, text
    return text


def check_launch_guard(executable, original):
    root = executable.parent
    owner = root / ".vinc-app-owner"
    manifest = root / ".vinc-owned-files"
    pending = root / ".vinc-app-pending"

    def rejected(marker, argument="--help"):
        result = subprocess.run([str(executable), argument], cwd=root, capture_output=True,
                                timeout=TIMEOUT_SECONDS)
        assert result.returncode == 1 and marker.name.encode() in result.stderr, result
        assert not (root / "vinc_data").exists()

    rejected(owner)
    owner.write_bytes(b"VINC-APP-1|old|old\n")
    rejected(owner)
    owner.write_bytes(b"VINC-APP-2|other|other\n")
    rejected(owner)
    shutil.copy2(original.parent / owner.name, owner)
    rejected(manifest)
    shutil.copy2(original.parent / manifest.name, manifest)
    pending.touch()
    rejected(pending)
    rejected(pending, "--vinc-module")
    pending.unlink()


def main():
    use_default_windows_error_mode()
    # Make cache writes observable even when the test runner suppresses or redirects them.
    os.environ.pop("PYTHONDONTWRITEBYTECODE", None)
    os.environ.pop("PYTHONPYCACHEPREFIX", None)
    original = Path(sys.argv[1]).resolve()
    fixture = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(prefix="vinc-python-部署-") as temporary:
        root = Path(temporary).resolve()
        executable = root / original.name
        shutil.copy2(original, executable)
        for library in original.parent.glob("*.dll"):
            shutil.copy2(library, root / library.name)
        # Exercise an actual App package, including supervised official Modules.
        # Omitting these resources tests repeated startup failure, not discovery.
        ignore_bytecode = shutil.ignore_patterns("__pycache__", "*.pyc")
        shutil.copytree(original.parent / "runtime", root / "runtime", ignore=ignore_bytecode)
        check_launch_guard(executable, original)
        package = root / "runtime/python/vinc"
        modules = root / "extensions/python"
        target = modules / "framework"
        shutil.copytree(fixture / "framework", target, ignore=ignore_bytecode)
        managed = root / "runtime/modules/python/ManagedProbe"
        managed.mkdir(parents=True)
        (managed / "ManagedProbe.py").write_text("raise RuntimeError('unused')", encoding="utf-8")
        alias = modules / "managedprobe"
        alias.mkdir()
        (alias / "managedprobe.py").write_text("raise RuntimeError('unused')", encoding="utf-8")
        # The retired path must not register a type or execute its entry.
        legacy = root / "modules/python/LegacyOnly"
        legacy.mkdir(parents=True)
        (legacy / "LegacyOnly.py").write_text("raise RuntimeError('legacy entry executed')", encoding="utf-8")
        # A different-case directory must not alias an existing registered type.
        collision = modules / "WEBUI"
        collision.mkdir()
        (collision / "WEBUI.py").write_text("raise RuntimeError('collision entry executed')", encoding="utf-8")
        (modules / "missingEntry").mkdir()
        (modules / "invalid.name").mkdir()
        # A nonrecursive scanner must not discover this inner directory.
        nested = target / "nested"
        nested.mkdir()
        (nested / "nested.py").write_text("raise RuntimeError('must not run')", encoding="utf-8")
        script = root / "smoke.tcl"
        commands = ["framework --name front health", "shell health front", "front status", "front caught",
                    "front invalid", "framework --name second", "second status", "help"]
        # Tcl normally stops on a nonzero command. These scenarios deliberately
        # exercise failures, so catch them and always request central shutdown.
        check_resources = (
            'set root [file dirname [file normalize [info script]]]\n'
            'if {[file normalize $::vinc::app_dir] eq $root && '
            '[file normalize [info library]] eq [file join $root runtime lib tcl9.1]} '
            '{puts TCL_RESOURCES_OK}\n'
        )
        script.write_text(check_resources + "".join("catch {" + command + "} result; puts $result\n"
                                                    for command in commands) +
                          "puts CENTRAL_STILL_ALIVE\nexit\n", encoding="utf-8")
        unrelated = root / "unrelated"
        unrelated.mkdir()
        output = run(executable, script, unrelated, sys.executable)
        assert "TCL_RESOURCES_OK" in output, output
        assert "PYTHON_READY front" in output, output
        assert "PYTHON_READY second" in output, output
        assert "PYTHON_STOPPED" in output, output
        assert "PYTHON_CONTEXT_REVOKED" in output, output
        assert 'ready=true health=healthy current=true reason="等待來源" changedAgoMs=' in output, output
        assert "PYTHON_HEALTH_STOP_CLOSED" in output, output
        assert "PYTHON_HEALTH_REVOKED" in output, output
        assert "missingEntry" in output and "invalid.name" in output, output
        assert "WEBUI" in output and "collision entry executed" not in output, output
        assert "unable to register " + str(collision).replace("\\", "/") in output.replace("\\", "/"), output
        assert "ManagedProbe" in output, output
        assert "unable to register " + alias.as_posix() in output.replace("\\", "/"), output
        assert "LegacyOnly" not in output and "legacy entry executed" not in output, output
        assert (legacy / "LegacyOnly.py").is_file(), "Discovery deleted legacy user files"
        # Default means PATH, not the Python selected when VINC was built.
        environment = dict(os.environ)
        environment["PATH"] = str(Path(sys.executable).parent) + os.pathsep + environment.get("PATH", "")
        output = run(executable, script, unrelated, environment=environment)
        assert "PYTHON_READY front" in output, output
        candidate_name = "python.exe" if os.name == "nt" else "python3"
        first = root / "first candidate"
        first.mkdir()
        candidate = first / candidate_name
        candidate.mkdir()
        search_environment = dict(environment)
        search_environment["PATH"] = str(first) + os.pathsep + environment["PATH"]
        output = run(executable, script, unrelated, environment=search_environment)
        assert "PYTHON_READY front" in output, output
        candidate.rmdir()
        if os.name != "nt":
            candidate.write_text("not executable", encoding="utf-8")
            candidate.chmod(0o600)
            output = run(executable, script, unrelated, candidate, search_environment)
            assert "PYTHON_READY" not in output, output
            output = run(executable, script, unrelated, environment=search_environment)
            assert "PYTHON_READY front" in output, output
            candidate.unlink()
            candidate.symlink_to(first / "missing-target")
            output = run(executable, script, unrelated, environment=search_environment)
            assert "PYTHON_READY front" in output, output
            candidate.unlink()
        # Once selected, an invalid executable must fail instead of falling back
        # to the compatible interpreter which is still later in PATH.
        candidate.write_bytes(b"not an executable image\n")
        candidate.chmod(0o700)
        output = run(executable, script, unrelated, environment=search_environment)
        assert "PYTHON_READY" not in output, output
        assert "All module processes exited" in output, output
        candidate.unlink()
        # Empty PATH segments do not mean cwd; an explicit '.' still does.
        cwd_candidate = unrelated / candidate_name
        cwd_candidate.write_bytes(b"not an executable image\n")
        cwd_candidate.chmod(0o700)
        empty_environment = dict(environment, PATH=os.pathsep + environment["PATH"] + os.pathsep)
        output = run(executable, script, unrelated, environment=empty_environment)
        assert "PYTHON_READY front" in output, output
        relative_environment = dict(environment, PATH="." + os.pathsep + environment["PATH"])
        output = run(executable, script, unrelated, environment=relative_environment)
        assert "PYTHON_READY" not in output, output
        cwd_candidate.unlink()
        # Preserve the venv spelling: resolving its symlink loses site-packages.
        venv = root / "中文 venv"
        subprocess.run([sys.executable, "-m", "venv", "--without-pip", str(venv)],
                       check=True, timeout=TIMEOUT_SECONDS)
        venv_bin = venv / ("Scripts" if os.name == "nt" else "bin")
        module_source = target / "framework.py"
        original_source = module_source.read_text(encoding="utf-8")
        module_source.write_text("import sys\nprint('SELECTED_PREFIX=' + sys.prefix)\n" + original_source,
                                 encoding="utf-8")
        venv_environment = dict(environment, PATH=str(venv_bin) + os.pathsep + environment["PATH"])
        output = run(executable, script, unrelated, environment=venv_environment)
        assert "SELECTED_PREFIX=" + str(venv) in output, output
        assert "PYTHON_READY front" in output, output
        module_source.write_text(original_source, encoding="utf-8")
        # Version mismatch must reject startup while the central stays operable.
        metadata = package / "_build.py"
        metadata.write_text(metadata.read_text(encoding="utf-8") + "\nVERSION = (3, 0)\n",
                            encoding="utf-8")
        output = run(executable, script, unrelated, sys.executable)
        assert "VINC requires CPython" in output, output
        assert "PYTHON_READY" not in output, output
        output = run(executable, script, unrelated, environment=environment)
        assert "VINC requires CPython" in output, output
        assert "PYTHON_READY" not in output, output
        # Runtime import failure has a traceback and remains a Module failure.
        shutil.copy2(original.parent / "runtime/python/vinc/_build.py", metadata)
        (target / "framework.py").write_text(
            "raise RuntimeError('EXPECTED_IMPORT_TRACEBACK')", encoding="utf-8")
        output = run(executable, script, unrelated, sys.executable)
        assert "EXPECTED_IMPORT_TRACEBACK" in output, output
        for directory in (target, package):
            unexpected = [path for path in directory.rglob("*")
                          if path.name == "__pycache__" or path.suffix == ".pyc"]
            if unexpected:
                raise AssertionError(f"Python Module left bytecode in the deployment: {unexpected}")
        print("Python Shell discovery and deployment passed")


if __name__ == "__main__":
    main()
