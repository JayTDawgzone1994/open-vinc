"""Explicit SDK installation; CMake still owns package contents and ABI checks."""

import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unicodedata


MANIFEST = ".vinc-sdk-install.json"
MANIFEST_FORMAT = 2
REGISTRY_ENTRY = "open-vinc-build-installer"
REGISTRY_KEY = r"Software\Kitware\CMake\Packages\vinc"
PROFILE = Path("lib/cmake/vinc/profile.txt")
SDK_DEFINITIONS = {
    "VINC_INSTALL_SDK": "ON",
    "VINC_BUILD_APPS": "OFF",
    "BUILD_TESTING": "OFF",
}
PROBE_TIMEOUT_SECONDS = 30
INSTALL_PHASES = {
    "check": "Check destination and build tools",
    "configure": "Configure SDK",
    "build": "Build SDK",
    "stage": "Stage and verify SDK",
    "replace": "Replace and verify installation",
    "register": "Register SDK with CMake",
}


class InstallOutput:
    """Presentation-only state; never drives installation or recovery decisions."""

    def __init__(self, args, display):
        self.display = display
        self.config = args.config
        self.destination = args.sdk_root or "(default location)"
        self.current_phase = "check"
        self.log_path = None
        self.declined = False
        self.verified = False
        self.installation = "Destination not replaced by this run."
        self.registration = "Not attempted."

    def phase(self, name, log_path=None):
        self.current_phase = name
        if log_path is not None:
            self.log_path = log_path

        number = list(INSTALL_PHASES).index(name) + 1
        self.display("\n[" + str(number) + "/" + str(len(INSTALL_PHASES)) + "] " + INSTALL_PHASES[name])

    def replacement(self, state):
        messages = {
            "unchanged": "Destination not replaced by this run.",
            "started": "Replacement started; if recovery fails, inspect destination and backup.",
            "restored": "Original destination restored; new SDK not installed.",
            "verified": "New SDK installed and verified.",
        }
        self.installation = messages[state]
        self.verified = state == "verified"

    def summary(self, outcome, reason=None):
        self.display("\nSDK installation " + outcome)
        if reason is not None:
            self.display("Stage: " + INSTALL_PHASES[self.current_phase])
            self.display("Reason: " + str(reason))

        self.display("Location: " + str(self.destination))
        self.display("Configuration: " + self.config)
        self.display("SDK status: " + self.installation)
        self.display("CMake registration: " + self.registration)
        if self.log_path is None:
            self.display("Log: not created for this run (build did not start).")
        else:
            self.display("Log: " + str(self.log_path) + " (bounded command output)")

        if self.verified:
            self.display("Explicit selection: -Dvinc_DIR=" + str(Path(self.destination) / "lib/cmake/vinc"))


def run_install(args, api):
    """Report SDK outcomes once while retaining child exit codes and Ctrl+C=130."""
    output = InstallOutput(args, api.display)
    api.display("Open-VINC SDK installation")
    try:
        code = install(args, api, output)
    except KeyboardInterrupt:
        output.summary("cancelled", "Interrupted by user.")
        return 130
    except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as error:
        output.summary("failed", error)
        return 1

    if code:
        output.summary("failed", "Command exited with code " + str(code) + "; see command output.")
    elif not output.declined:
        output.summary("completed")

    return code


def default_root():
    if sys.platform == "win32":
        local = os.environ.get("LOCALAPPDATA")
        if not local:
            raise RuntimeError("LOCALAPPDATA is missing; provide --sdk-root")

        return Path(local) / "OpenVINC" / "sdk"

    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / "OpenVINC" / "sdk"

    data = os.environ.get("XDG_DATA_HOME")
    base = Path(data) if data else Path.home() / ".local" / "share"
    if not base.is_absolute():
        raise RuntimeError("XDG_DATA_HOME must be absolute; provide --sdk-root")

    return base / "open-vinc" / "sdk"


def reject_link(path):
    info = path.lstat()
    # Windows junctions are reparse points, even when is_symlink() is false.
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
        raise RuntimeError("SDK paths must not contain links/reparse points: " + str(path))
    return info


def linux_mounts():
    # ismount misses same-device bind mounts. Include files mounted into a
    # tree, not just directories, before authorizing recursive cleanup.
    if not sys.platform.startswith("linux"):
        return set()
    paths = set()
    with Path("/proc/self/mountinfo").open(encoding="utf-8", errors="surrogateescape") as stream:
        for line in stream:
            name = line.split(" ")[4]
            paths.add(re.sub(r"\\([0-7]{3})", lambda match: chr(int(match[1], 8)), name))
    return paths


def reject_mount(path, mounts=None):
    if mounts is None:
        mounts = linux_mounts()
    if str(path) in mounts or (sys.platform == "darwin" and path.is_mount()):
        raise RuntimeError("Refusing to replace a mounted SDK path: " + str(path))


def sibling(root, suffix):
    # Transaction records never supply a path to a rename or cleanup operation.
    return root.with_name("." + root.name + ".sdk-" + suffix)


def present(path):
    try:
        reject_link(path)
    except FileNotFoundError:
        return False
    return True


def checked_root(path, repository, build_directory=None):
    path = Path(os.path.abspath(path.expanduser()))
    # The same path is passed to CMake's literal-prefix inventory checks.
    if any(char in str(path) for char in "[]?*;"):
        raise RuntimeError("Unsupported glob/list character in SDK destination: " + str(path))
    for ancestor in reversed([path, *path.parents]):
        if not present(ancestor):
            break
        if ancestor != path and ancestor.name:
            if (present(ancestor / MANIFEST) or present(ancestor / PROFILE)
                    or present(ancestor / ".vinc-sdk-export.lock")
                    or present(sibling(ancestor, "pending")) or present(sibling(ancestor, "committed"))):
                raise RuntimeError("Cannot nest SDK installations: " + str(ancestor))
        if present(ancestor / ".vinc-app-owner") or present(ancestor / ".vinc-app-pending"):
            raise RuntimeError("Cannot install an SDK inside an App: " + str(ancestor))

    if path.name and present(path):
        reject_mount(path)

    path = path.resolve()
    if path == Path(path.anchor) or path == Path.home().resolve():
        raise RuntimeError("Use a dedicated SDK directory, not a filesystem/user root")

    protected = [repository.resolve()]
    if build_directory is not None:
        protected.append(build_directory.resolve())

    for directory in protected:
        if path == directory or path in directory.parents or directory in path.parents:
            raise RuntimeError("SDK installation must be outside source/build trees: " + str(path))

    registry = Path.home().resolve() / ".cmake"
    if path == registry or registry in path.parents or path in registry.parents:
        raise RuntimeError("Use a dedicated directory outside the CMake user registry: " + str(path))

    return path


def inventory(root):
    """No traversal through links; the manifest covers empty directories as well."""
    reject_link(root)
    mounts = linux_mounts()
    reject_mount(root, mounts)
    files = {}
    directories = []

    def on_error(error):
        # os.walk otherwise silently treats inaccessible subtrees as empty.
        raise error

    for directory, names, filenames in os.walk(root, onerror=on_error, followlinks=False):
        current = Path(directory)
        spellings = {}
        for name in names + filenames:
            key = unicodedata.normalize("NFC", name).casefold()
            previous = spellings.setdefault(key, name)
            if previous != name or (current == root and key == MANIFEST and name != MANIFEST):
                raise RuntimeError("SDK path collision: " + str(current / name))
            if (name[-1] in ". " or re.search(r'[\x00-\x1f<>:"\\|?*]', name)
                    or re.fullmatch(r"(con|prn|aux|nul|com[1-9]|lpt[1-9])(\..*)?", name, re.I)):
                raise RuntimeError("Non-portable SDK path: " + str(current / name))

        for name in names:
            child = current / name
            reject_link(child)
            reject_mount(child, mounts)
            directories.append(child.relative_to(root).as_posix())

        for name in filenames:
            child = current / name
            info = reject_link(child)
            reject_mount(child, mounts)
            if not stat.S_ISREG(info.st_mode):
                raise RuntimeError("Non-regular file in SDK: " + str(child))

            relative = child.relative_to(root).as_posix()
            if relative == MANIFEST:
                continue

            with child.open("rb") as handle:
                digest = hashlib.file_digest(handle, "sha256").hexdigest()
            files[relative] = [digest, info.st_mode & 0o111]

    return {"files": files, "directories": sorted(directories)}


def read_record(path):
    if not stat.S_ISREG(reject_link(path).st_mode):
        raise RuntimeError("Not a regular SDK record: " + str(path))
    record = json.loads(path.read_text(encoding="utf-8"))
    if (not isinstance(record, dict) or record.get("format") != MANIFEST_FORMAT
            or record.get("owner") != REGISTRY_ENTRY):
        raise RuntimeError("Unknown SDK format; use a clean directory and rebuild: " + str(path))
    return record


def contents_of(record, path):
    contents = record.get("inventory") if isinstance(record, dict) else None
    if (not isinstance(contents, dict) or not isinstance(contents.get("files"), dict)
            or not isinstance(contents.get("directories"), list)
            or not all(isinstance(item, str) for item in contents["directories"])):
        raise RuntimeError("Invalid SDK inventory: " + str(path))
    # No manifest can confer ownership of a sibling file or an App data
    # directory. Only the SDK's four installed subtrees are ever disposable.
    for name in [*contents["files"], *contents["directories"]]:
        parts = name.split("/")
        if (parts[0] not in ("bin", "include", "lib", "share")
                or any(part in ("", ".", "..") for part in parts)
                or "\\" in name or ":" in name
                or (parts[0] == "share" and len(parts) > 1 and parts[1] != "vinc")):
            raise RuntimeError("Invalid SDK ownership scope in " + str(path) + ": " + name)
    if not {PROFILE.as_posix(), "lib/cmake/vinc/vincConfig.cmake"} <= contents["files"].keys():
        raise RuntimeError("Missing SDK metadata in " + str(path))
    return contents


def write_record(path, record):
    # A crash must not leave a half-written temporary file in the SDK tree.
    workspace = path.parent.parent if path.name == MANIFEST else path.parent
    descriptor, name = tempfile.mkstemp(prefix=".vinc-sdk-", dir=workspace)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
            json.dump(record, stream, indent=2, sort_keys=True)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(name, path)
    finally:
        Path(name).unlink(missing_ok=True)


def inspect_install(root, *, pending_ok=False):
    if not pending_ok and present(sibling(root, "pending")):
        raise RuntimeError("Uncommitted SDK; run the installer to recover " + str(root))
    if not present(root):
        return None

    reject_mount(root)
    if not root.is_dir():
        raise RuntimeError("SDK destination is not a directory: " + str(root))

    if not any(root.iterdir()):
        return None

    marker = root / MANIFEST
    if not marker.is_file():
        raise RuntimeError("Directory is not an installer-owned SDK; choose an empty dedicated directory: " + str(root))

    record = read_record(marker)
    if "pending" in record and not pending_ok:
        raise RuntimeError("Uncommitted SDK; run the installer to recover " + str(root))
    actual = inventory(root)
    expected = contents_of(record, marker)
    if expected != actual:
        files = expected["files"]
        changed = [name for name in files.keys() | actual["files"].keys()
                   if files.get(name) != actual["files"].get(name)]
        changed.extend(set(expected["directories"]) ^ set(actual["directories"]))
        raise RuntimeError("SDK has added, missing or modified files; preserve your changes before updating: "
                           + str(root / min(changed, default="")))

    if not (root / PROFILE).is_file() or not (root / "lib/cmake/vinc/vincConfig.cmake").is_file():
        raise RuntimeError("SDK package metadata is missing: " + str(root))

    if record.get("profile") != (root / PROFILE).read_text(encoding="utf-8"):
        raise RuntimeError("SDK profile and ownership manifest disagree: " + str(root))

    return record


def seal(root):
    contents = inventory(root)
    record = {"format": MANIFEST_FORMAT, "owner": REGISTRY_ENTRY,
              "profile": (root / PROFILE).read_text(encoding="utf-8"), "inventory": contents}
    contents_of(record, root / MANIFEST)
    write_record(root / MANIFEST, record)
    return record


def register(root, display):
    """Update our one entry only. CMake does not order competing registry entries."""
    location = str(root / "lib" / "cmake" / "vinc")
    if os.name == "nt":
        import winreg
        with winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, REGISTRY_KEY, 0,
                               winreg.KEY_READ | winreg.KEY_WRITE) as key:
            count = winreg.QueryInfoKey(key)[1]
            others = [winreg.EnumValue(key, index)[0] for index in range(count)]
            if any(name != REGISTRY_ENTRY for name in others):
                display("Warning: other Vinc registry entries exist; use explicit vinc_DIR to select this SDK.")

            winreg.SetValueEx(key, REGISTRY_ENTRY, 0, winreg.REG_SZ, location)
        return

    directory = Path.home() / ".cmake" / "packages" / "vinc"
    for path in reversed([directory, *directory.parents]):
        present(path)
    directory.mkdir(parents=True, exist_ok=True)
    present(directory / REGISTRY_ENTRY)
    if any(entry.name != REGISTRY_ENTRY for entry in directory.iterdir()):
        display("Warning: other Vinc registry entries exist; use explicit vinc_DIR to select this SDK.")

    descriptor, name = tempfile.mkstemp(prefix=".vinc-register-", dir=directory)
    temporary = Path(name)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            handle.write(location + "\n")
            handle.flush()
            os.fsync(handle.fileno())

        os.replace(temporary, directory / REGISTRY_ENTRY)
    finally:
        temporary.unlink(missing_ok=True)


PROBE_PACKAGE = """
set(_VINC_SDK_INSTALL_PROBE ON)
find_package(vinc CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${expected_package}")
get_target_property(actual vinc::sdk VINC_PACKAGE_DIRECTORY)
if(NOT TARGET vinc::ribosome OR NOT actual OR NOT vinc_CONFIG)
    message(FATAL_ERROR "Missing SDK package or target metadata")
endif()
file(REAL_PATH "${expected_package}" expected)
file(REAL_PATH "${actual}" actual)
file(REAL_PATH "${vinc_CONFIG}" actual_config)
if(NOT actual_config STREQUAL "${expected}/vincConfig.cmake" OR NOT actual STREQUAL expected)
    message(FATAL_ERROR "Wrong SDK. Expected ${expected}, found ${actual_config}, target ${actual}")
endif()
include("${expected}/VerifyInstall.cmake")
"""


def verify(root, args, api, cmake, ninja, identity, environment, log):
    # The probe is outside the SDK so validation cannot pollute its ownership list.
    with tempfile.TemporaryDirectory(prefix=".vinc-sdk-probe-", dir=root.parent) as name:
        source = Path(name)
        (source / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.21)\n"
            "project(vinc_sdk_probe LANGUAGES CXX)\n"
            "set(CMAKE_CXX_STANDARD 23)\n"
            "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
            "set(CMAKE_CXX_EXTENSIONS OFF)\n" + PROBE_PACKAGE +
            "add_executable(probe main.cpp)\n"
            "vinc_enable_msvc_utf8_link(probe)\n"
            "target_link_libraries(probe PRIVATE vinc::sdk)\n", encoding="utf-8")
        (source / "main.cpp").write_text(
            "#include <vinc/error.hpp>\n"
            "int main() {\n"
            "    const auto text = vinc::error_to_string(vinc::Error{});\n"
            "    return text.empty() ? 1 : 0;\n"
            "}\n", encoding="utf-8")
        binary = source / "build"
        command = [cmake, "-S", str(source), "-B", str(binary), "-G", "Ninja",
                   "-DCMAKE_MAKE_PROGRAM=" + ninja, "-DCMAKE_BUILD_TYPE=" + args.config,
                   "-DCMAKE_CXX_COMPILER=" + identity["CXX"]["path"],
                   "-Dexpected_package:PATH=" + str(root / "lib/cmake/vinc"),
                   "-Dvinc_DIR:PATH=" + str(root / "lib/cmake/vinc")]
        if os.name == "nt":
            # The optional LINK launcher uses the installer interpreter even
            # when the user selected a build Python outside PATH.
            command.append("-DPython3_EXECUTABLE:FILEPATH=" + sys.executable)
        for command in (command, [cmake, "--build", str(binary)]):
            if api.run_step(command, source, environment, log):
                raise RuntimeError("Installed SDK validation failed")

        executable = binary / ("probe.exe" if os.name == "nt" else "probe")
        result = subprocess.run([str(executable)], cwd=source, env=environment,
                                timeout=PROBE_TIMEOUT_SECONDS, capture_output=True)
        if result.returncode:
            log.write(result.stdout.decode("utf-8", errors="replace"))
            log.write(result.stderr.decode("utf-8", errors="replace"))
            raise RuntimeError("Installed SDK probe failed: " + str(result.returncode))


def directory_id(directory):
    info = reject_link(directory)
    if not stat.S_ISDIR(info.st_mode):
        raise RuntimeError("Expected SDK directory: " + str(directory))
    return [info.st_dev, info.st_ino]


def cleanup_copy(directory, expected, identity):
    """A killed cleanup may leave a subset. Keep the ownership proof until last."""
    if not present(directory):
        return

    if directory_id(directory) != identity:
        raise RuntimeError("Different SDK directory; retained at " + str(directory))
    reject_mount(directory)
    marker = directory / MANIFEST
    if any(directory.iterdir()):
        if expected is None or not present(marker) or read_record(marker) != expected:
            raise RuntimeError("Unknown SDK backup; retained at " + str(directory))

        remaining = inventory(directory)
        original = contents_of(expected, marker)
        if (not remaining["files"].items() <= original["files"].items()
                or not set(remaining["directories"]) <= set(original["directories"])):
            raise RuntimeError("SDK backup changed; retained at " + str(directory))

        for child in directory.iterdir():
            if child == marker:
                continue
            if child.is_dir():
                shutil.rmtree(child)
            else:
                child.unlink()
        marker.unlink()

    directory.rmdir()


def check_copy(directory, expected, identity):
    if (not present(directory) or directory_id(directory) != identity
            or inspect_install(directory, pending_ok=True) != expected):
        raise RuntimeError("Expected SDK changed or missing; inspect " + str(directory))


def pending_copy(transaction):
    # A stale recovery record alone must never authorize discarding a
    # committed installation, even if the directory and files still match.
    encoded = json.dumps(transaction, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return dict(transaction["new"], pending=hashlib.sha256(encoded).hexdigest())


def complete_copy(directory, transaction):
    current = read_record(directory / MANIFEST)
    if current == transaction["new"]:
        return
    if current != pending_copy(transaction):
        raise RuntimeError("SDK replacement marker changed; inspect " + str(directory))
    write_record(directory / MANIFEST, transaction["new"])


def rollback(root, transaction, staged=None):
    # Check the previous copy before moving anything. On a hard stop, even a
    # first installation with no backup must not be mistaken for a success.
    backup = sibling(root, "backup")
    discard = sibling(root, "discard")
    restored = False
    if transaction["old_id"] is not None and not present(backup):
        check_copy(root, transaction["old"], transaction["old_id"])
    else:
        if transaction["old_id"] is not None:
            check_copy(backup, transaction["old"], transaction["old_id"])
        elif present(backup):
            raise RuntimeError("Unexpected SDK backup; inspect " + str(backup))

        if present(root):
            check_copy(root, pending_copy(transaction), transaction["new_id"])
            destination = staged or discard
            if present(destination):
                raise RuntimeError("SDK rollback destination occupied: " + str(destination))
            root.rename(destination)
            restored = True

        if present(backup):
            backup.rename(root)
            restored = True

    if staged is None:
        cleanup_copy(discard, pending_copy(transaction), transaction["new_id"])
    elif present(discard):
        check_copy(discard, pending_copy(transaction), transaction["new_id"])
        if present(staged):
            raise RuntimeError("SDK staging directory unexpectedly occupied: " + str(staged))
        discard.rename(staged)
    if staged is not None and present(staged) and directory_id(staged) == transaction["new_id"]:
        complete_copy(staged, transaction)
    sibling(root, "pending").unlink()
    return restored


def finish_cleanup(root, transaction):
    backup = sibling(root, "backup")
    try:
        complete_copy(root, transaction)
        if transaction["old_id"] is not None:
            cleanup_copy(backup, transaction["old"], transaction["old_id"])
        sibling(root, "committed").unlink()
    except (OSError, RuntimeError, ValueError) as error:
        raise RuntimeError("New SDK installed, but old SDK cleanup failed; inspect "
                           + str(backup) + ": " + str(error)) from error


def recovery_needed(root):
    return any(present(sibling(root, suffix)) for suffix in ("pending", "committed", "backup", "discard"))


def recover(root):
    """Called under the destination lock before a new SDK is built or replaced."""
    pending = sibling(root, "pending")
    committed = sibling(root, "committed")
    if not recovery_needed(root):
        return
    if present(pending) == present(committed):
        raise RuntimeError("Ambiguous SDK transaction; preserve and inspect copies beside " + str(root))

    transaction = read_record(pending if present(pending) else committed)
    if (transaction.get("destination") != root.name or "old_id" not in transaction or "new_id" not in transaction
            or not isinstance(transaction.get("new"), dict) or "old" not in transaction
            or (transaction["old"] is not None and not isinstance(transaction["old"], dict))
            or (transaction["old_id"] is None and transaction["old"] is not None)):
        raise RuntimeError("Invalid SDK recovery record for " + str(root))

    contents_of(transaction["new"], root)
    if transaction["old"] is not None:
        contents_of(transaction["old"], root)
    if present(pending):
        rollback(root, transaction)
    else:
        actual = inspect_install(root, pending_ok=True)
        if directory_id(root) != transaction["new_id"] or actual not in (pending_copy(transaction), transaction["new"]):
            raise RuntimeError("Committed SDK changed; inspect " + str(root))
        finish_cleanup(root, transaction)


def replace_install(root, staged, expected, verify_final, report=None):
    """A single record rename commits the verified SDK. Before it, always roll back."""
    if recovery_needed(root):
        raise RuntimeError("Previous SDK update needs recovery; inspect " + str(root))

    replacement = inspect_install(staged)
    if replacement is None:
        raise RuntimeError("Missing staged SDK at " + str(staged))
    if inspect_install(root) != expected:
        raise RuntimeError("SDK changed after confirmation; refusing replacement")

    pending = sibling(root, "pending")
    committed = sibling(root, "committed")
    backup = sibling(root, "backup")
    candidate = sibling(root, "discard")
    transaction = {"format": MANIFEST_FORMAT, "owner": REGISTRY_ENTRY, "destination": root.name,
                   "old_id": directory_id(root) if present(root) else None,
                   "new_id": directory_id(staged), "old": expected, "new": replacement}
    write_record(pending, transaction)
    try:
        # From this point even a stop between the two public renames leaves
        # both copies at fixed, recoverable locations. Never replay a path
        # from an interrupted process's temporary staging directory.
        write_record(staged / MANIFEST, pending_copy(transaction))
        staged.rename(candidate)
        if report is not None:
            report("started")
        if transaction["old_id"] is not None:
            root.rename(backup)
        candidate.rename(root)
        verify_final()
        check_copy(root, pending_copy(transaction), transaction["new_id"])
        pending.rename(committed)
    except BaseException:
        # Ctrl+C may arrive immediately after a successful rename. The record
        # on disk, not an in-memory flag, determines which version survived.
        if present(committed):
            if report is not None:
                report("verified")
            raise
        try:
            restored = rollback(root, transaction, staged)
        except (RuntimeError, OSError, ValueError) as error:
            raise RuntimeError("SDK rollback blocked; old SDK: " + str(backup)
                               + "; new SDK: " + str(root) + "; " + str(error)) from error
        if report is not None:
            report("restored" if restored else "unchanged")
        raise

    if report is not None:
        report("verified")
    finish_cleanup(root, transaction)


def lock_directory(api, directory, *, export_guard=None):
    for parent in reversed([directory, *directory.parents]):
        present(parent)

    directory.mkdir(parents=True, exist_ok=True)
    reject_link(directory)
    reject_mount(directory)
    lock = directory / ".vinc-build.lock"
    if any(entry not in (lock, export_guard) for entry in directory.iterdir()):
        raise RuntimeError("Unexpected files in SDK lock directory: " + str(directory))
    if export_guard is not None and present(export_guard):
        info = reject_link(export_guard)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_size != 0:
            raise RuntimeError("Unsafe SDK export lock: " + str(export_guard))
    if present(lock):
        info = reject_link(lock)
        # build_lock initializes an empty file. Do not write through a hard
        # link, reparse point or a pre-existing special file.
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_size != 1:
            raise RuntimeError("Unsafe SDK lock file: " + str(lock))
    return api.build_lock(directory)


@contextlib.contextmanager
def destination_lock(api, root):
    # file(LOCK) uses POSIX record locks, not flock, and may truncate its
    # file before trying the lock. Keep the shared file empty and separate
    # from the wrapper's lock so same-process reentry is still rejected.
    directory = root.with_name("." + root.name + ".install-lock")
    guard = directory / ".vinc-export.lock"
    with lock_directory(api, directory, export_guard=guard):
        with guard.open("a+b") as stream:
            try:
                if os.name == "nt":
                    import msvcrt
                    msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.lockf(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError as error:
                raise RuntimeError("Another SDK export owns " + str(root)) from error
            yield


def registration_directory():
    return Path.home() / ".cmake" / ".vinc-registration-lock"


def registration_lock(api):
    # All SDK destinations replace one per-user registry value. Acquire this
    # lock last and only for registration, never for a whole SDK build.
    return lock_directory(api, registration_directory())


def install(args, api, output=None):
    output = output or InstallOutput(args, api.display)
    output.phase("check")
    root = checked_root(args.sdk_root or default_root(), api.ROOT, args.build_dir)
    output.destination = root
    api.display("Location: " + str(root) + "\nConfiguration: " + args.config)
    if recovery_needed(root):
        with destination_lock(api, root):
            checked_root(root, api.ROOT, args.build_dir)
            recover(root)
            api.display("Previous SDK transaction recovered at " + str(root))

    expected = inspect_install(root)
    if expected is not None:
        api.display("Existing SDK: " + str(root) + "\nProfile: " + expected["profile"])
        api.display("Update from checkout: " + str(api.ROOT) + " (" + args.config + ")")
        try:
            answer = input("Replace this SDK after building and validating the new SDK? [y/N] ")
        except EOFError:
            answer = ""

        if answer.strip().lower() not in ("y", "yes"):
            output.declined = True
            api.display("SDK installation cancelled; no changes made.")
            return 0

    # Refusal above creates neither build files nor installation/registry state.
    with destination_lock(api, root):
        checked_root(root, api.ROOT, args.build_dir)
        recover(root)
        if inspect_install(root) != expected:
            raise RuntimeError("SDK changed while waiting for installation; run again")

        for key, value in SDK_DEFINITIONS.items():
            args.definitions.append(key + "=" + value)
            args.cache_values[key] = value

        def finish(cmake, ninja, directory, identity, environment, log):
            output.phase("stage")
            checked_root(root, api.ROOT, directory)
            # Avoid sudo/DESTDIR unexpectedly redirecting package output.
            environment = dict(environment)
            environment.pop("DESTDIR", None)
            with tempfile.TemporaryDirectory(prefix="." + root.name + ".stage-", dir=root.parent) as name:
                staged = Path(name) / "sdk"
                command = [cmake, "--install", str(directory), "--component", "VincSDK",
                           "--config", args.config, "--prefix", str(staged)]
                if api.run_step(command, args.source, environment, log):
                    raise RuntimeError("SDK installation failed; previous SDK was not replaced")

                verify(staged, args, api, cmake, ninja, identity, environment, log)
                seal(staged)
                output.phase("replace")
                replace_install(root, staged, expected,
                                lambda: verify(root, args, api, cmake, ninja, identity, environment, log),
                                report=output.replacement)

            output.phase("register")
            if not args.no_register:
                output.registration = "Update attempted; completion not confirmed."
                try:
                    with registration_lock(api):
                        register(root, api.display)
                except (RuntimeError, OSError) as error:
                    output.registration = "Failed; use explicit vinc_DIR."
                    raise RuntimeError("SDK installed, but CMake registration failed: " + str(error)) from error

                output.registration = "Updated for this user; existing project caches unchanged."
            else:
                output.registration = "Skipped (--no-register); existing registration unchanged."
                api.display(output.registration)

            return 0

        return api.build(args, after_build=finish, progress=output.phase)
