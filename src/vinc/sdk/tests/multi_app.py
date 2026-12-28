"""Exercise per-App composition, real deployment and official startup isolation."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import shutil
import subprocess
import sys
import tempfile
from multi_app_runtime import verify_coexistence


BUILD_TIMEOUT_SECONDS = 900
APP_TIMEOUT_SECONDS = 30
STARTUP_FAILURE_TIMEOUT_SECONDS = 60
CLEANUP_TIMEOUT_SECONDS = 10
BUILD_JOBS = 2


def run(command, *, success=True, timeout=BUILD_TIMEOUT_SECONDS, env=None):
    # A timed-out App may own child Modules. Kill only this test's process tree,
    # not every matching executable or unrelated central on the machine.
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, encoding="utf-8", errors="replace",
                          start_new_session=os.name != "nt", env=env) as process:
        try:
            stdout, stderr = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"],
                               capture_output=True, timeout=CLEANUP_TIMEOUT_SECONDS)
            else:
                os.killpg(process.pid, signal.SIGKILL)
            process.kill()
            process.communicate(timeout=CLEANUP_TIMEOUT_SECONDS)
            raise
    output = stdout + stderr
    if (process.returncode == 0) != success:
        raise RuntimeError(f"Command failed: {command}\n{output}")
    return output


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_snapshot(executable, installed):
    built = executable.parent / ".vinc-owned-files"
    copied = installed / built.name
    require(digest(built) == digest(copied), f"Installation changed the build manifest of {executable}")
    snapshot = json.loads(built.read_text(encoding="utf-8"))
    require(snapshot["version"] == 2, f"Invalid manifest format in {built}")
    expected = snapshot["files"][executable.name]["sha256"]
    require(expected == digest(executable) == digest(installed / executable.name),
            f"Executable hash mismatch for {executable}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cmake", required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--generator", default="Ninja", choices=("Ninja",))
    parser.add_argument("--make-program", required=True)
    parser.add_argument("--config", required=True)
    parser.add_argument("--python", required=True)
    parser.add_argument("--work", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk-build", type=Path)
    mode.add_argument("--source", type=Path)
    args = parser.parse_args()
    # Each invocation needs a fresh binary tree to prove target exclusion, while
    # retaining failed artifacts for diagnosis rather than deleting user files.
    args.work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="run-", dir=args.work.resolve()))
    print(f"Artifacts: {work}", flush=True)
    source = work / "source"
    build = work / "build"
    fixture = Path(__file__).with_name("multi_app")
    shutil.copytree(fixture, source, dirs_exist_ok=True)
    configure = [args.cmake, "-S", str(source), "-B", str(build), "-G", args.generator,
                 f"-DCMAKE_CXX_COMPILER={args.compiler}", f"-DCMAKE_MAKE_PROGRAM={args.make_program}",
                 f"-DCMAKE_BUILD_TYPE={args.config}",
                 f"-DPython3_EXECUTABLE={sys.executable}"]
    python_path = str(Path(args.python).absolute()).replace("\\", "\\\\").replace('"', '\\"')
    # System/Custom must resolve to the same interpreter without a CMake override.
    os.environ["PATH"] = str(Path(args.python).parent) + os.pathsep + os.environ.get("PATH", "")
    # Let the App's own interpreter flags determine whether imports leave files behind.
    os.environ.pop("PYTHONDONTWRITEBYTECODE", None)
    os.environ.pop("PYTHONPYCACHEPREFIX", None)
    custom_config = source / "second/app.config"
    with custom_config.open("a", encoding="utf-8") as output:
        output.write(f'\nCONFIG_VINC_PYTHON_CUSTOM=y\nCONFIG_VINC_PYTHON_EXECUTABLE="{python_path}"\n')
    if args.sdk_build:
        sdk = work / "sdk"
        run([args.cmake, "--install", str(args.sdk_build), "--component", "VincSDK", "--prefix", str(sdk)])
        configure.append(f"-Dvinc_DIR={(sdk / 'lib/cmake/vinc').as_posix()}")
        deployment_script = sdk / "share/vinc/deploy/app_deploy.py"
    else:
        configure.append(f"-DVINC_SOURCE={args.source.resolve().as_posix()}")
        deployment_script = args.source / "src/vinc/sdk/deploy/app_deploy.py"
    run(configure)
    print("Configured three Apps with late Module/message registration", flush=True)
    build_command = [args.cmake, "--build", str(build), "--config", args.config,
                     "--parallel", str(BUILD_JOBS)]

    def recorded(name, extension="path"):
        return (build / f"{name}-{args.config}.{extension}").read_text(encoding="utf-8").strip()

    # Each App is declared in a sibling subdirectory. Its package must still
    # belong to the consuming project's output root, including with an SDK.
    for app in ("First", "Second", "Third"):
        executable = Path(recorded(app))
        expected_directory = build / "output" / app / args.config
        require(executable.parent == expected_directory,
                f"{app} output directory: expected {expected_directory}, got {executable.parent}")
    print("Verified shared output root and independent App directories", flush=True)

    run(build_command + ["--target", "First"])
    print("Built First without Second's Module or Python binding", flush=True)
    require(not Path(recorded("SecondModule")).exists(), "First built Second's Module")
    require(not Path(recorded("native")).exists(), "Python-disabled App built the native binding")
    shared = Path(recorded("SharedModule"))
    # Ribosome intentionally regenerates its entire output on every build.
    # Prove one shared compile within one multi-target build, not unchanged
    # mtimes across separate invocations of that existing generation policy.
    output = run(build_command + ["--target", "Second", "Third", "StalledOfficial"])
    normalized = output.replace("\\", "/")
    require(normalized.count("Building CXX object CMakeFiles/SharedModule.dir/module.cpp") == 1,
            f"Shared Module was not compiled once in the combined build:\n{output}")
    print("Built Second/Third together with one shared Module and Python binding", flush=True)
    native = Path(recorded("native"))
    require(shared.is_file() and native.is_file(), "Shared build artifacts are missing")
    require(recorded("First", "python").endswith("-NOTFOUND"), "First acquired Python dependency")
    require(recorded("Second", "python") == recorded("Third", "python") == "vinc_python_native",
            "Python Apps did not share one binding target")

    for app, expected, excluded in (("First", "FirstModule", "SecondModule"),
                                    ("Second", "SecondModule", "FirstModule"),
                                    ("Third", "SharedModule", "FirstModule")):
        generated = Path(recorded(app, "generated"))
        catalog = (generated / "module_catalog.hpp").read_text(encoding="utf-8")
        require(f'"{expected}"' in catalog and f'"{excluded}"' not in catalog, "Catalog isolation failed")
        require(all(f'"{kind}"' in catalog for kind in ("webUi", "bagRecorder", "vincNetwork", "vincControl")),
                "Official Modules missing")
        require(f"runtime/modules/native/SharedModule/{shared.name}" in catalog, "Shared Plugin is missing")
        require(shared.as_posix() not in catalog, "Catalog retains build-tree paths")
        require(f"{app}_vinc_ui" in recorded(app, "selection"), "App-local UI missing")
        ui_header = (generated / "vinc_ui_paths.hpp").read_text(encoding="utf-8")
        require('"runtime/ui"' in ui_header and '"extensions/ui"' in ui_header, "Unexpected UI roots")
        require("vinc_data" not in ui_header, "UI resources were mixed into user data")
        executable = Path(recorded(app))
        destination = executable.parent
        network = destination / "runtime/modules/native/vincNetwork"
        require(network.is_dir() and any(path.is_file() for path in network.iterdir()),
                "Disabled network service must still be deployed")
        control = destination / "runtime/modules/native/vincControl"
        require(control.is_dir() and any(path.is_file() for path in control.iterdir()),
                "Disabled control service must still be deployed")
        if app != "First":
            module = destination / "runtime/modules/python/ScriptPeer/ScriptPeer.py"
            require(module.is_file(), "Selected Python Module was not deployed")
        else:
            require(not (destination / "runtime/modules/python/ScriptPeer").exists(),
                    "Python-disabled App received a Python Module")
        output = run([str(executable), "--shell-port", "0"], timeout=APP_TIMEOUT_SECONDS)
        require(f"{app}_SCRIPT_OK" in output and "APP_TEST_FAILED" not in output, output)
        require(f"{expected} SELF_HOST_OK 42" in output, output)
        require("All module processes exited" in output, output)
        if app != "First":
            require("PYTHON_MODULE_OK" in output, output)
            require(not (module.parent / "__pycache__").exists(), f"{app} cached ScriptPeer bytecode")
        print(f"PASS: {app} catalog/script/identity and real Host execution", flush=True)

    # Install exactly one App, then a second into the same prefix. Live data is
    # not an installation input, and sibling App ownership stays separate.
    built_second = Path(recorded("Second"))
    local_extension = built_second.parent / "extensions/build-only.txt"
    local_extension.parent.mkdir()
    local_extension.write_text("local extension", encoding="utf-8")
    package = work / "package"
    run([args.cmake, "--install", str(build), "--prefix", str(package), "--component", "VincApp_First"])
    require((package / "First").is_dir() and not (package / "Second").exists(), "Individual install failed")
    run([args.cmake, "--install", str(build), "--prefix", str(package), "--component", "VincApp_Second"])
    moved = work / "moved-package"
    package.rename(moved)
    for app in ("First", "Second"):
        executable = Path(recorded(app))
        check_snapshot(executable, moved / app)
        require(not (moved / app / "vinc_data").exists(), "Install included live App data")
        require(not (moved / app / "extensions").exists(), "Install included local extensions")
    first = moved / "First" / Path(recorded("First")).name
    output = run([str(first), "--shell-port", "0"], timeout=APP_TIMEOUT_SECONDS)
    require("First_SCRIPT_OK" in output and "APP_TEST_FAILED" not in output, output)
    require("bag: idle" in output and "[OK] Web UI ready" in output, output)
    output = run([str(first), "--shell-port", "0"],
                 env=dict(os.environ, VINC_TEST_STOP_UI="1"), timeout=APP_TIMEOUT_SECONDS)
    require("First_SCRIPT_OK" in output and "APP_TEST_FAILED" not in output, output)
    require((moved / "Second/runtime/modules/python/ScriptPeer/ScriptPeer.py").is_file(),
            "Install omitted selected Python Module")
    peer = moved / "Second/extensions/python/ManualPeer/ManualPeer.py"
    peer.parent.mkdir(parents=True)
    shutil.copy2(source / "ScriptPeer.py", peer)
    second = moved / "Second" / Path(recorded("Second")).name
    output = run([str(second), "--shell-port", "0", "--python", args.python], timeout=APP_TIMEOUT_SECONDS)
    require("Second_SCRIPT_OK" in output and "PYTHON_MODULE_OK" in output and "APP_TEST_FAILED" not in output, output)
    verify_coexistence(first, second, args.python, work, run, require)

    # Bind failure is local to UI. Bag is ready and the script still completes.
    with socket.socket() as occupied:
        if os.name != "nt":
            # Prior HTTP checks leave TIME_WAIT sockets, not live listeners.
            # POSIX reuse permits rebinding those while still rejecting a listener.
            occupied.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        occupied.bind(("127.0.0.1", 31411))
        occupied.listen()
        environment = dict(os.environ, VINC_TEST_UI_UNAVAILABLE="1")
        output = run([str(first), "--shell-port", "0"], env=environment, timeout=APP_TIMEOUT_SECONDS)
    require("[FAIL] Web UI failed" in output, output)
    require("First_SCRIPT_OK" in output and "bag: idle" in output and "APP_TEST_FAILED" not in output, output)

    # Missing official Plugin is also isolated, without disguising command failure.
    recorder = next((first.parent / "runtime/modules/native/bagRecorder").iterdir())
    hidden = recorder.with_suffix(recorder.suffix + ".hidden")
    recorder.rename(hidden)
    try:
        environment = dict(os.environ, VINC_TEST_BAG_UNAVAILABLE="1")
        output = run([str(first), "--shell-port", "0"], env=environment, timeout=APP_TIMEOUT_SECONDS)
        require("[FAIL] Bag Recorder failed" in output and "First_SCRIPT_OK" in output
                and "APP_TEST_FAILED" not in output, output)
    finally:
        hidden.rename(recorder)
    print("PASS: isolated installation, relocation, UI bind and Bag load failure", flush=True)

    ui_plugin = next((first.parent / "runtime/modules/native/webUi").iterdir())
    backup = ui_plugin.with_suffix(ui_plugin.suffix + ".backup")
    ui_plugin.rename(backup)
    try:
        shutil.copy2(Path(recorded("StalledOfficial")), ui_plugin)
        output = run([str(first), "--shell-port", "0"],
                     env=dict(os.environ, VINC_TEST_UI_UNAVAILABLE="1"),
                     timeout=STARTUP_FAILURE_TIMEOUT_SECONDS)
        require("[FAIL] Web UI failed" in output, output)
        require("bag: idle" in output and "First_SCRIPT_OK" in output
                and "APP_TEST_FAILED" not in output and "All module processes exited" in output, output)
    finally:
        # The destination is our copied fixture, never an input Plugin artifact.
        backup.replace(ui_plugin)
    print("PASS: stalled official loader has bounded failure and later startup continues", flush=True)

    first_plan = Path(recorded("First", "generated")) / "deployment.plan"
    second_plan = Path(recorded("Second", "generated")) / "deployment.plan"
    first_owned = first.parent / ".vinc-owned-files"
    before = digest(first_owned)
    deployment = [sys.executable, "-B", str(deployment_script)]
    output = run(deployment + ["--plan", str(second_plan), "--output", str(built_second.parent),
                               "--install", str(first.parent)], success=False)
    require("belongs to another App" in output and digest(first_owned) == before, output)
    contents = first_plan.read_text(encoding="utf-8")
    plugin = next(row for row in contents.splitlines() if "\truntime/modules/native/" in row)
    _, plugin_source, _ = plugin.split("\t")
    for name, row, diagnostic in (
        ("duplicate", plugin, "paths collide"),
        ("traversal", f"file\t{plugin_source}\truntime/../escape", "Invalid managed deployment path"),
    ):
        invalid = work / f"{name}.plan"
        invalid.write_text(contents + row + "\n", encoding="utf-8")
        output = run(deployment + ["--plan", str(invalid), "--output", str(first.parent)], success=False)
        require(diagnostic in output and digest(first_owned) == before, output)
        require(not (first.parent / "escape").exists(), "Malformed plan escaped runtime")

    notice = second.parent / "runtime/licenses/open-vinc/NOTICE"
    notice.unlink()
    run([args.cmake, "--install", str(build), "--prefix", str(moved), "--component", "VincApp_Second"])
    require(notice.is_file(), "Deleted managed license was not repaired")

    # Reuse Third's binding while Second drops, reacquires and retires its own copy.
    enabled_config = custom_config.read_text(encoding="utf-8")
    disabled_config = "CONFIG_VINC_MODULE_SecondModule=y\n# CONFIG_VINC_APP_PYTHON is not set\n"
    modified = second.parent / "runtime/python/vinc/__init__.py"
    extra = second.parent / "runtime/unselected/local.txt"
    preserved = second.parent / "vinc_data/test.txt"
    preserved.parent.mkdir(exist_ok=True)
    preserved.write_text("private", encoding="utf-8")
    for enabled in (False, True, False):
        if not enabled:
            modified.write_text("# User modified former package file\n", encoding="utf-8")
        extra.parent.mkdir()
        extra.write_text("retired", encoding="utf-8")
        custom_config.write_text(enabled_config if enabled else disabled_config, encoding="utf-8")
        run(configure)
        run(build_command + ["--target", "Second"])
        run([args.cmake, "--install", str(build), "--prefix", str(moved), "--component", "VincApp_Second"])
        check_snapshot(built_second, second.parent)
        require(local_extension.read_text(encoding="utf-8") == "local extension", "Build deleted manual file")
        require(not (second.parent / "extensions/build-only.txt").exists(), "Install imported manual file")
        require(not extra.parent.exists(), "Extra managed tree was not retired")
        require(preserved.read_text(encoding="utf-8") == "private", "Install changed preserved data")
        require(digest(peer) == digest(source / "ScriptPeer.py"), "User Python Module changed")
        require(digest(first_owned) == before, "Updating Second changed First's manifest")
        require((first.parent / "runtime/modules/native/SharedModule" / shared.name).is_file(), "Sibling Plugin deleted")
        if not enabled:
            require(not modified.exists(), "Modified retired Python resource survived")
        for executable in (Path(recorded("Second")), second):
            root = executable.parent
            module = root / "runtime/modules/python/ScriptPeer"
            output = run([str(executable), "--shell-port", "0"], timeout=APP_TIMEOUT_SECONDS)
            require("Second_SCRIPT_OK" in output and "APP_TEST_FAILED" not in output, output)
            require("Python Module failed" not in output and "Python discovery failed" not in output, output)
            require("SecondModule SELF_HOST_OK 42" in output, output)
            require("All module processes exited" in output, output)
            if enabled:
                require((module / "ScriptPeer.py").is_file() and "PYTHON_MODULE_OK" in output, output)
                require(not (module / "__pycache__").exists(), f"Cached ScriptPeer bytecode in {module}")
            else:
                require(not module.exists(), f"Deselected Python Module directory retained: {module}")
                require(not (root / "runtime/modules/native/SharedModule" / shared.name).exists(), "Stale Plugin retained")
                require(not (root / "runtime/python/vinc" / native.name).exists(), "Stale binding retained")
        print(f"PASS: Second Python enabled={enabled}, build and relocated App startup and cleanup", flush=True)
    print("PASS: ownership/path rejection, resource repair and isolated off/on/off cleanup", flush=True)

    # Restore valid configuration after each negative check; no file deletion is needed.
    output = run(configure + ["-DRESERVED_TYPE=ON"], success=False)
    require("reserved for the official" in output, output)
    run(configure + ["-DRESERVED_TYPE=OFF"])
    print("PASS: shared Plugin/Python reuse, official UI isolation and reserved-name rejection", flush=True)


if __name__ == "__main__":
    main()
