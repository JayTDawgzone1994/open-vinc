"""SDK ownership, confirmation, rollback and package-registry contracts."""

import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import uuid


ROOT = Path(__file__).resolve().parents[2]
SDK_SPEC = importlib.util.spec_from_file_location("vinc_sdk_installer_tests", ROOT / "tools/sdk_install.py")
SDK = importlib.util.module_from_spec(SDK_SPEC)
SDK_SPEC.loader.exec_module(SDK)

SPEC = importlib.util.spec_from_file_location("vinc_build_sdk_tests", ROOT / "build.py")
BUILD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(BUILD)


class InstallTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vinc-sdk-test-")
        self.addCleanup(self.temporary.cleanup)
        self.work = Path(self.temporary.name).resolve()
        self.root = self.work / "sdk with spaces"
        self.staged = self.work / "staged"
        isolated = mock.patch.object(SDK, "registration_directory", return_value=self.work / "registry-lock")
        isolated.start()
        self.addCleanup(isolated.stop)

    def make_sdk(self, directory, version="old"):
        config = directory / "lib/cmake/vinc"
        config.mkdir(parents=True)
        (config / "profile.txt").write_text(version, encoding="utf-8")
        (config / "vincConfig.cmake").write_text("# fixture " + version, encoding="utf-8")
        return SDK.seal(directory)

    def test_modes_and_rejected_combinations(self):
        self.assertEqual(BUILD.arguments([]).config, "Debug")
        args = BUILD.arguments(["--install-vinc-sdk"])
        self.assertEqual(args.config, "Release")
        directory = BUILD.default_build_directory(args, {"CXX": {"id": "GNU"}})
        self.assertIn("-sdk-release", directory.name)
        for options in (["--sdk-root", str(self.root)], ["--no-register"],
                        ["--install-vinc-sdk", "--target", "one"],
                        ["--install-vinc-sdk", "-DVINC_BUILD_APPS=ON"],
                        ["--install-vinc-sdk", "-DCMAKE_INSTALL_PREFIX=somewhere"]):
            with self.subTest(options=options), mock.patch("sys.stderr", io.StringIO()):
                with self.assertRaises(SystemExit):
                    BUILD.arguments(options)

    def test_no_or_eof_has_no_build_or_filesystem_effects(self):
        self.make_sdk(self.root)
        before = SDK.inventory(self.work)
        for answer in ("n", "", "anything", EOFError()):
            args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
            kwargs = {"side_effect": answer} if isinstance(answer, Exception) else {"return_value": answer}
            with mock.patch("builtins.input", **kwargs), mock.patch.object(BUILD, "build") as build:
                self.assertEqual(SDK.install(args, BUILD), 0)
                build.assert_not_called()
            self.assertEqual(SDK.inventory(self.work), before)

    def test_cli_helper_does_not_import_foreign_tools_package(self):
        self.make_sdk(self.root)
        foreign = self.work / "python-path"
        (foreign / "tools").mkdir(parents=True)
        (foreign / "tools/__init__.py").write_text("raise RuntimeError('foreign tools imported')\n", encoding="utf-8")
        environment = dict(os.environ)
        environment["PYTHONPATH"] = str(foreign)
        result = subprocess.run([sys.executable, "-B", str(ROOT / "build.py"), "--install-vinc-sdk",
                                 "--sdk-root", str(self.root)], input="n\n", env=environment,
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("no changes made", result.stdout)

    def test_unknown_directory_and_modified_files_rejected(self):
        self.root.mkdir()
        (self.root / "personal.txt").write_text("keep", encoding="utf-8")
        with self.assertRaisesRegex(RuntimeError, "not an installer-owned"):
            SDK.inspect_install(self.root)
        (self.root / "personal.txt").unlink()
        self.make_sdk(self.root)
        for path in (self.root / "extra.txt", self.root / "lib/cmake/vinc/profile.txt"):
            path.write_text("modified", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "added, missing or modified"):
                SDK.inspect_install(self.root)
            if path.name == "extra.txt":
                path.unlink()

    def test_extra_empty_directory_rejected(self):
        self.make_sdk(self.root)
        (self.root / "personal").mkdir()
        with self.assertRaisesRegex(RuntimeError, "added, missing or modified"):
            SDK.inspect_install(self.root)

    def test_unsafe_destinations_rejected(self):
        for path in (ROOT, ROOT / "build/sdk", ROOT.parent, Path.home(), Path.home() / ".cmake/packages"):
            with self.subTest(path=path), self.assertRaises(RuntimeError):
                SDK.checked_root(path, ROOT)
        self.assertEqual(SDK.checked_root(self.root, ROOT), self.root)

    def test_sdk_and_app_containment(self):
        self.make_sdk(self.root)
        with self.assertRaisesRegex(RuntimeError, "nest SDK"):
            SDK.checked_root(self.root / "other-configuration", ROOT)
        (self.root / SDK.MANIFEST).unlink()
        with self.assertRaisesRegex(RuntimeError, "nest SDK"):
            SDK.checked_root(self.root / "nested-in-export", ROOT)
        app = self.work / "MyApp"
        app.mkdir()
        for marker in (".vinc-app-owner", ".vinc-app-pending"):
            (app / marker).touch()
            with self.assertRaisesRegex(RuntimeError, "inside an App"):
                SDK.checked_root(app / "runtime" / "sdk", ROOT)
            (app / marker).unlink()

    def test_profile_equality_does_not_identify_contents(self):
        previous = self.make_sdk(self.root)
        self.make_sdk(self.staged)
        (self.staged / "lib/other").write_bytes(b"new")
        replacement = SDK.seal(self.staged)
        self.assertEqual(previous["profile"], replacement["profile"])
        self.assertNotEqual(previous, replacement)
        moved = self.work / "搬移 SDK"
        self.staged.rename(moved)
        self.assertEqual(replacement, SDK.inspect_install(moved))
        marker = moved / SDK.MANIFEST
        SDK.write_record(marker, dict(replacement, format=1))
        with self.assertRaisesRegex(RuntimeError, "clean directory"):
            SDK.inspect_install(moved)

    @unittest.skipIf(os.name == "nt", "POSIX permissions")
    def test_executable_permission_is_part_of_the_inventory(self):
        self.make_sdk(self.root)
        generator = self.root / "bin/ribosome"
        generator.parent.mkdir()
        generator.touch(mode=0o755)
        SDK.seal(self.root)
        generator.chmod(0o644)
        with self.assertRaisesRegex(RuntimeError, "ribosome"):
            SDK.inspect_install(self.root)

    def test_symlink_rejected_without_touching_target(self):
        target = self.work / "target"
        target.mkdir()
        try:
            self.root.symlink_to(target, target_is_directory=True)
        except OSError:
            self.skipTest("OS does not grant symbolic-link creation")
        with self.assertRaises(RuntimeError):
            SDK.checked_root(self.root, ROOT)
        self.assertTrue(target.is_dir())

    @unittest.skipUnless(os.name == "nt", "Windows junction")
    def test_windows_junction_rejected(self):
        target = self.work / "target"
        target.mkdir()
        result = subprocess.run(["cmd", "/d", "/c", "mklink", "/J", str(self.root), str(target)],
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        try:
            with self.assertRaisesRegex(RuntimeError, "reparse"):
                SDK.checked_root(self.root, ROOT)
            self.assertTrue(target.is_dir())
        finally:
            self.root.rmdir()

    def test_successful_update_removes_old_files(self):
        old = self.make_sdk(self.root)
        new = self.make_sdk(self.staged, "new")
        SDK.replace_install(self.root, self.staged, old, lambda: None)
        self.assertEqual(SDK.inspect_install(self.root), new)
        self.assertFalse(self.staged.exists())
        self.assertFalse(self.root.with_name("." + self.root.name + ".sdk-backup").exists())

    def test_verification_error_or_interrupt_restores_old_sdk(self):
        for failure in (RuntimeError("validation failure"), KeyboardInterrupt()):
            with self.subTest(failure=failure):
                old = self.make_sdk(self.root) if not self.root.exists() else SDK.inspect_install(self.root)
                if not self.staged.exists():
                    self.make_sdk(self.staged, "new")
                with self.assertRaises(type(failure)):
                    SDK.replace_install(self.root, self.staged, old, mock.Mock(side_effect=failure))
                self.assertEqual(SDK.inspect_install(self.root), old)
                self.assertEqual((self.staged / SDK.PROFILE).read_text(), "new")

    def test_failed_second_rename_restores_old_sdk(self):
        old = self.make_sdk(self.root)
        self.make_sdk(self.staged, "new")
        rename = Path.rename
        def fail_new(path, destination):
            if path == self.staged:
                raise PermissionError("locked")
            return rename(path, destination)
        with mock.patch.object(Path, "rename", fail_new), self.assertRaises(PermissionError):
            SDK.replace_install(self.root, self.staged, old, lambda: None)
        self.assertEqual(SDK.inspect_install(self.root), old)

    def test_interrupt_after_first_rename_restores_old_sdk(self):
        old = self.make_sdk(self.root)
        self.make_sdk(self.staged, "new")
        rename = Path.rename
        def interrupt_after_move(path, destination):
            result = rename(path, destination)
            if path == self.root:
                raise KeyboardInterrupt()
            return result
        with mock.patch.object(Path, "rename", interrupt_after_move), self.assertRaises(KeyboardInterrupt):
            SDK.replace_install(self.root, self.staged, old, lambda: None)
        self.assertEqual(SDK.inspect_install(self.root), old)

    def test_install_lock_rejects_second_installer(self):
        self.make_sdk(self.root)
        first = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
        second = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
        def run_second(args, after_build, progress):
            return SDK.install(second, BUILD)
        with mock.patch("builtins.input", return_value="y"), mock.patch.object(BUILD, "build", side_effect=run_second):
            with self.assertRaisesRegex(RuntimeError, "Another build"):
                SDK.install(first, BUILD)

    def test_independent_destinations_share_registration_lock(self):
        with SDK.registration_lock(BUILD):
            with self.assertRaisesRegex(RuntimeError, "Another build"):
                with SDK.registration_lock(BUILD):
                    self.fail("Two installers could replace the same registry entry")
        with SDK.registration_lock(BUILD):
            self.assertTrue(SDK.registration_directory().is_dir())

    def kill_update(self, root, stage):
        staged = self.work / (root.name + "-new")
        new = self.make_sdk(staged, "new")
        # Bypass all Python cleanup handlers to exercise a fresh process's
        # recovery decisions rather than the normal exception rollback.
        script = """
import os
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import sdk_install as sdk
root = Path(sys.argv[2])
staged = Path(sys.argv[3])
at = sys.argv[4]
def terminate(step):
    if step == at:
        os._exit(85)
rename = Path.rename
def move(source, destination):
    rename(source, destination)
    if source == root:
        terminate("backed-up")
Path.rename = move
remove = sdk.shutil.rmtree
def cleanup(path):
    remove(path)
    terminate("cleanup")
sdk.shutil.rmtree = cleanup
sdk.replace_install(root, staged, sdk.inspect_install(root), lambda: terminate("verify"), terminate)
"""
        result = subprocess.run([sys.executable, "-B", "-c", script, str(ROOT / "tools"),
                                 str(root), str(staged), stage], capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 85, result.stderr)
        return new

    def test_hard_stop_before_and_after_commit(self):
        for stage in ("started", "backed-up", "verify", "verified", "cleanup"):
            with self.subTest(stage=stage):
                root = self.work / stage
                old = self.make_sdk(root)
                new = self.kill_update(root, stage)
                if stage in ("started", "backed-up", "verify"):
                    with self.assertRaisesRegex(RuntimeError, "Uncommitted"):
                        SDK.inspect_install(root)
                SDK.recover(root)
                self.assertEqual(SDK.inspect_install(root), new if stage in ("verified", "cleanup") else old)
                self.assertFalse(SDK.recovery_needed(root))

    def test_hard_stop_on_first_install_cannot_imply_success(self):
        for stage in ("verify", "verified"):
            with self.subTest(stage=stage):
                root = self.work / stage
                new = self.kill_update(root, stage)
                SDK.recover(root)
                if stage == "verify":
                    self.assertFalse(root.exists())
                else:
                    self.assertEqual(SDK.inspect_install(root), new)
                self.assertFalse(SDK.recovery_needed(root))

    def test_replayed_first_install_rollback_cannot_delete_the_verified_sdk(self):
        new = self.make_sdk(self.staged, "first")
        pending = SDK.sibling(self.root, "pending")
        recorded = []
        SDK.replace_install(self.root, self.staged, None, lambda: recorded.append(pending.read_bytes()))
        pending.write_bytes(recorded[0])
        with self.assertRaisesRegex(RuntimeError, "changed or missing"):
            SDK.recover(self.root)
        self.assertEqual(SDK.inspect_install(self.root, pending_ok=True), new)

    def test_manifest_cannot_grant_ownership_of_other_content(self):
        original = self.make_sdk(self.root)
        personal = self.root / "personal.txt"
        personal.write_bytes(b"keep")
        marker = self.root / SDK.MANIFEST
        SDK.write_record(marker, dict(original, inventory=SDK.inventory(self.root)))
        with self.assertRaisesRegex(RuntimeError, "ownership scope"):
            SDK.inspect_install(self.root)
        self.assertEqual(personal.read_bytes(), b"keep")
        self.assertEqual(json.loads(marker.read_text(encoding="utf-8"))["profile"], original["profile"])

    def test_lock_does_not_initialize_a_hard_link_to_user_data(self):
        directory = self.work / "lock"
        directory.mkdir()
        personal = self.work / "personal.txt"
        personal.touch()
        try:
            (directory / ".vinc-build.lock").hardlink_to(personal)
        except OSError:
            self.skipTest("Hard links unavailable")
        with self.assertRaisesRegex(RuntimeError, "Unsafe SDK lock"):
            with SDK.lock_directory(BUILD, directory):
                self.fail("Unsafe lock acquired")
        self.assertEqual(personal.read_bytes(), b"")

    def test_untrusted_transaction_cannot_redirect_rollback(self):
        self.make_sdk(self.root)
        self.kill_update(self.root, "verify")
        pending = SDK.sibling(self.root, "pending")
        transaction = SDK.read_record(pending)
        other = self.work / "unrelated"
        other.mkdir()
        (other / "asset.txt").write_bytes(b"keep")
        SDK.write_record(pending, dict(transaction, destination="../unrelated"))
        with self.assertRaisesRegex(RuntimeError, "Invalid SDK recovery"):
            SDK.recover(self.root)
        self.assertEqual((other / "asset.txt").read_bytes(), b"keep")
        SDK.write_record(pending, transaction)
        SDK.recover(self.root)
        self.assertFalse(SDK.recovery_needed(self.root))

    def test_same_device_mount_inside_a_backup_blocks_cleanup(self):
        self.make_sdk(self.root)
        self.kill_update(self.root, "verified")
        backup = SDK.sibling(self.root, "backup")
        with mock.patch.object(SDK, "linux_mounts", return_value={str(backup / "lib")}):
            with self.assertRaisesRegex(RuntimeError, "mounted SDK"):
                SDK.recover(self.root)
        self.assertEqual((backup / SDK.PROFILE).read_bytes(), b"old")
        SDK.recover(self.root)
        self.assertFalse(SDK.recovery_needed(self.root))

    def test_hard_stop_preserves_edits_and_the_only_backup(self):
        old = self.make_sdk(self.root)
        self.kill_update(self.root, "verify")
        extra = self.root / "data.txt"
        extra.write_bytes(b"keep")
        with self.assertRaisesRegex(RuntimeError, "data.txt"):
            SDK.recover(self.root)
        self.assertEqual(extra.read_bytes(), b"keep")
        self.assertEqual(SDK.inspect_install(SDK.sibling(self.root, "backup")), old)
        extra.unlink()
        SDK.recover(self.root)
        self.assertEqual(SDK.inspect_install(self.root), old)

    def test_recovery_never_trusts_a_changed_backup(self):
        self.make_sdk(self.root)
        new = self.kill_update(self.root, "verified")
        backup = SDK.sibling(self.root, "backup")
        extra = backup / "personal.txt"
        extra.write_bytes(b"keep")
        with self.assertRaisesRegex(RuntimeError, "cleanup failed"):
            SDK.recover(self.root)
        self.assertEqual(extra.read_bytes(), b"keep")
        self.assertEqual(SDK.inspect_install(self.root), new)
        extra.unlink()
        SDK.recover(self.root)
        self.assertFalse(SDK.recovery_needed(self.root))

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_package_probe_rejects_fallback_and_a_foreign_target(self):
        chosen = self.work / "指定 SDK" / "lib/cmake/vinc"
        other = self.work / "alternate" / "lib/cmake/vinc"
        fixture = """
add_library(vinc::sdk INTERFACE IMPORTED)
add_executable(vinc::ribosome IMPORTED)
set_property(TARGET vinc::sdk PROPERTY VINC_PACKAGE_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
"""
        for directory in (chosen, other):
            directory.mkdir(parents=True)
            (directory / "VerifyInstall.cmake").write_text("# fixture", encoding="utf-8")
        (other / "vincConfig.cmake").write_text(fixture, encoding="utf-8")
        (self.work / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.21)\nproject(probe LANGUAGES NONE)\n" + SDK.PROBE_PACKAGE,
            encoding="utf-8")
        for case in ("missing", "foreign", "correct"):
            with self.subTest(case=case):
                if case == "foreign":
                    (chosen / "vincConfig.cmake").write_text(
                        fixture.replace("${CMAKE_CURRENT_LIST_DIR}", other.as_posix()), encoding="utf-8")
                elif case == "correct":
                    (chosen / "vincConfig.cmake").write_text(fixture, encoding="utf-8")
                result = subprocess.run(["cmake", "-S", str(self.work), "-B", str(self.work / case),
                                         "-DCMAKE_PREFIX_PATH=" + str(other),
                                         "-Dvinc_DIR:PATH=" + str(chosen), "-Dexpected_package:PATH=" + str(chosen)],
                                        capture_output=True, timeout=30)
                self.assertEqual(result.returncode == 0, case == "correct", result.stderr)
                if case == "foreign":
                    self.assertIn(b"Wrong SDK", result.stderr)

    def export(self, root, extra=""):
        script = self.work / "export.cmake"
        template = ROOT / "src/vinc/sdk/cmake/CheckInstall.cmake.in"
        script.write_text("cmake_minimum_required(VERSION 3.21)\n" +
                          template.read_text(encoding="utf-8").replace("@CMAKE_BUILD_TYPE@", "Debug") + extra,
                          encoding="utf-8")
        environment = dict(os.environ)
        if os.name == "nt":
            prefix = root
            environment.pop("DESTDIR", None)
        else:
            prefix = Path("/") / root.name
            environment["DESTDIR"] = str(self.work)
        return subprocess.run(["cmake", "-DCMAKE_INSTALL_CONFIG_NAME=Debug",
                               "-DCMAKE_INSTALL_PREFIX:PATH=" + str(prefix), "-P", str(script)],
                              capture_output=True, env=environment, timeout=30)

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_direct_export_requires_empty_actual_prefix(self):
        self.root.mkdir()
        for contents in (None, ".hidden", SDK.MANIFEST):
            with self.subTest(contents=contents):
                if contents:
                    (self.root / contents).write_bytes(b"keep")
                result = self.export(self.root)
                self.assertEqual(result.returncode == 0, contents is None, result.stderr)
                if contents:
                    self.assertEqual((self.root / contents).read_bytes(), b"keep")
                    (self.root / contents).unlink()
                else:
                    (self.root / ".vinc-sdk-export.lock").unlink()

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_direct_export_never_treats_a_literal_directory_as_a_glob(self):
        root = self.work / "sdk[v1]"
        root.mkdir()
        personal = root / "personal.txt"
        personal.write_bytes(b"keep")
        result = self.export(root)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(list(root.iterdir()), [personal])
        self.assertEqual(personal.read_bytes(), b"keep")
        with self.assertRaisesRegex(RuntimeError, "Unsupported glob"):
            SDK.checked_root(root, ROOT)

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_direct_export_and_installer_share_destination_lock(self):
        args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])

        def contend(args, after_build, progress):
            result = self.export(self.root)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(self.root.exists())
            return 7

        with mock.patch.object(BUILD, "build", side_effect=contend):
            self.assertEqual(SDK.install(args, BUILD), 7)
        # Test the opposite order without sleeps. CMake waits for this
        # second process while still holding its process-scoped export lock.
        probe = self.work / "probe.py"
        probe.write_text(f"""
from pathlib import Path
import sys
sys.path.insert(0, {str(ROOT)!r})
import build
sdk_install = build.load_helper("sdk_install")
try:
    with sdk_install.destination_lock(build, Path(sys.argv[1])):
        raise AssertionError("Installer acquired an active export lock")
except RuntimeError as error:
    if "Another SDK export" not in str(error):
        raise
""", encoding="utf-8")
        result = self.export(self.root, f"""
execute_process(COMMAND "{Path(sys.executable).as_posix()}" -B "{probe.as_posix()}" "${{sdk_root}}"
    COMMAND_ERROR_IS_FATAL ANY TIMEOUT 10)
""")
        self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_export_lock_does_not_truncate_existing_files(self):
        directory = self.root.with_name("." + self.root.name + ".install-lock")
        directory.mkdir()
        other = directory / ".vinc-export.lock"
        other.write_bytes(b"keep")
        result = self.export(self.root)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"Unsafe SDK export lock", result.stderr)
        with self.assertRaisesRegex(RuntimeError, "Unsafe SDK export lock"):
            with SDK.destination_lock(BUILD, self.root):
                self.fail("Acquired an unrelated file")
        self.assertEqual(other.read_bytes(), b"keep")
        self.assertFalse(self.root.exists())

    @unittest.skipUnless(os.name == "posix" and shutil.which("cmake"), "POSIX FIFO and CMake")
    def test_direct_export_rejects_fifo_before_open(self):
        for path in (self.root.with_name("." + self.root.name + ".install-lock") / ".vinc-export.lock",
                     self.root / SDK.PROFILE):
            with self.subTest(path=path):
                path.parent.mkdir(parents=True)
                os.mkfifo(path)
                result = self.export(self.root)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"Expected regular SDK metadata file", result.stderr)
                self.assertTrue(path.is_fifo())
                path.unlink()

    @unittest.skipUnless(shutil.which("cmake"), "CMake not installed")
    def test_direct_export_checks_entire_ui_inventory_and_compiled_config(self):
        template = ROOT / "src/vinc/sdk/cmake/VerifyInstall.cmake.in"
        verify = template.read_text(encoding="utf-8")
        version = (ROOT / "src/VERSION").read_text(encoding="ascii").strip()
        verify = verify.replace("@VINC_SDK_VERSION@", version)
        for name in ("sdk_tcl_files", "sdk_messages", "sdk_binding_files", "sdk_pybind_files", "sdk_headers"):
            verify = verify.replace(f"@{name}@", "include/vinc/config.hpp")
        verify = verify.replace("@CMAKE_EXECUTABLE_SUFFIX@", ".exe" if os.name == "nt" else "")
        verify = verify.replace("@VINC_CONFIG_HASH@", hashlib.sha256(b"").hexdigest())
        # Create the declared minimum fixture plus a generated bundle whose
        # name cannot appear in a configure-time list of required files.
        fixture = verify[:verify.index("foreach(relative IN LISTS sdk_required)")] + r"""
foreach(relative IN LISTS sdk_required)
    file(WRITE "${sdk_root}/${relative}" "")
endforeach()
set(tool_version "${sdk_root}/share/vinc/tools/vinc-pytools/VERSION")
file(WRITE "${tool_version}" "@VINC_SDK_VERSION@\n")
set(ui "${sdk_root}/share/vinc/ui")
file(WRITE "${ui}/app/main.js" "bundle")
file(GLOB_RECURSE assets RELATIVE "${ui}" "${ui}/app/*" "${ui}/plugins/*")
foreach(asset IN LISTS assets)
    file(SHA256 "${ui}/${asset}" sha)
    set(row "${sha} ${asset}\n")
    file(APPEND "${ui}/sdk-ui.sha256" "${row}")
endforeach()
""".replace("@VINC_SDK_VERSION@", version)
        for name, edit in (
                ("complete", ""),
                ("changed-version", 'file(WRITE "${tool_version}" "stale")'),
                ("omission", 'file(STRINGS "${ui}/sdk-ui.sha256" rows)\n'
                             'list(FILTER rows EXCLUDE REGEX "main.js$")\n'
                             'list(JOIN rows "\\n" rows)\n'
                             'file(WRITE "${ui}/sdk-ui.sha256" "${rows}\\n")'),
                ("duplicate", 'file(APPEND "${ui}/sdk-ui.sha256" "${row}")'),
                ("changed-header", 'file(WRITE "${sdk_root}/include/vinc/config.hpp" "stale")')):
            with self.subTest(name=name):
                root = self.work / name
                result = self.export(root, fixture + edit + "\n" + verify)
                self.assertEqual(result.returncode == 0, name == "complete", result.stderr)
                self.assertEqual((root / ".vinc-sdk-export.lock").exists(), name != "complete")
                if name in ("omission", "duplicate"):
                    self.assertIn(b"SDK UI inventory does not match", result.stderr)
                elif name == "changed-version":
                    self.assertIn(b"vinc-pytools VERSION differs", result.stderr)
                elif name == "changed-header":
                    self.assertIn(b"config.hpp differs", result.stderr)

    def test_interrupted_backup_and_changed_sdk_rejected(self):
        old = self.make_sdk(self.root)
        self.make_sdk(self.staged, "new")
        backup = self.root.with_name("." + self.root.name + ".sdk-backup")
        backup.mkdir()
        with self.assertRaisesRegex(RuntimeError, "needs recovery"):
            SDK.replace_install(self.root, self.staged, old, lambda: None)
        backup.rmdir()
        (self.root / "additional").write_text("keep", encoding="utf-8")
        with self.assertRaises(RuntimeError):
            SDK.replace_install(self.root, self.staged, old, lambda: None)

    def test_build_failure_preserves_existing_install(self):
        old = self.make_sdk(self.root)
        args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
        with mock.patch("builtins.input", return_value="y"), mock.patch.object(BUILD, "build", return_value=7):
            self.assertEqual(SDK.install(args, BUILD), 7)
        self.assertEqual(SDK.inspect_install(self.root), old)

    def test_install_failure_and_registration_failure_boundaries(self):
        old = self.make_sdk(self.root)
        for fail_install in (True, False):
            args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
            def build(args, after_build, progress):
                return after_build("cmake", "ninja", self.work / "build", {}, {}, io.StringIO())
            def install_command(command, *unused):
                staged = Path(command[command.index("--prefix") + 1])
                self.make_sdk(staged, "new")
                return 1 if fail_install else 0
            with mock.patch("builtins.input", return_value="y"), \
                    mock.patch.object(BUILD, "build", side_effect=build), \
                    mock.patch.object(BUILD, "run_step", side_effect=install_command), \
                    mock.patch.object(SDK, "verify"), \
                    mock.patch.object(SDK, "register", side_effect=PermissionError("denied")) as register:
                with self.assertRaisesRegex(RuntimeError, "installation failed" if fail_install else "registration failed"):
                    SDK.install(args, BUILD)
                if fail_install:
                    register.assert_not_called()
                    self.assertEqual(SDK.inspect_install(self.root), old)
                else:
                    self.assertEqual((self.root / SDK.PROFILE).read_text(), "new")

    def test_output_tracks_real_install_outcomes(self):
        for scenario in ("success", "no-register", "build", "stage", "verify", "register"):
            with self.subTest(scenario=scenario):
                destination = self.work / scenario
                old = self.make_sdk(destination)
                arguments = ["--install-vinc-sdk", "--sdk-root", str(destination)]
                if scenario == "no-register":
                    arguments.append("--no-register")
                args = BUILD.arguments(arguments)
                lines = []
                log_path = self.work / (scenario + ".log")

                def build(args, after_build, progress):
                    progress("configure", log_path)
                    progress("build", log_path)
                    if scenario == "build":
                        return 7
                    return after_build("cmake", "ninja", self.work / "build", {}, {}, io.StringIO())

                def install_command(command, *unused):
                    staged = Path(command[command.index("--prefix") + 1])
                    self.make_sdk(staged, "new")
                    return 1 if scenario == "stage" else 0

                def verify(root, *unused):
                    if scenario == "verify" and root == destination:
                        raise RuntimeError("final probe failed")

                with mock.patch("builtins.input", return_value="y"), \
                        mock.patch.object(BUILD, "display", side_effect=lines.append), \
                        mock.patch.object(BUILD, "build", side_effect=build), \
                        mock.patch.object(BUILD, "run_step", side_effect=install_command), \
                        mock.patch.object(SDK, "verify", side_effect=verify), \
                        mock.patch.object(SDK, "register") as register:
                    if scenario == "register":
                        register.side_effect = PermissionError("registration denied")
                    result = SDK.run_install(args, BUILD)

                text = "\n".join(lines)
                self.assertIn("Configuration: Release", text)
                self.assertIn("Log: " + str(log_path), text)
                if scenario in ("success", "no-register"):
                    self.assertEqual(result, 0)
                    self.assertEqual(text.count("SDK installation completed"), 1)
                    headings = ["[" + str(index) + "/6]" for index in range(1, 7)]
                    self.assertEqual(sorted(headings, key=text.index), headings)
                    self.assertIn("SDK status: New SDK installed and verified.", text)
                    if scenario == "no-register":
                        register.assert_not_called()
                        self.assertIn("Skipped (--no-register)", text)
                    else:
                        self.assertIn("Updated for this user", text)
                else:
                    self.assertEqual(result, 7 if scenario == "build" else 1)
                    self.assertIn("SDK installation failed", text)
                    self.assertNotIn("SDK installation completed", text)
                    if scenario == "verify":
                        self.assertIn("Stage: Replace and verify installation", text)
                        self.assertIn("Original destination restored", text)
                    elif scenario == "register":
                        self.assertIn("Stage: Register SDK with CMake", text)
                        self.assertIn("SDK status: New SDK installed and verified.", text)
                        self.assertIn("CMake registration: Failed", text)
                    else:
                        self.assertIn("Destination not replaced by this run", text)
                        self.assertNotIn("[5/6]", text)

                if scenario in ("build", "stage", "verify"):
                    self.assertEqual(SDK.inspect_install(destination), old)

    def test_cancel_and_early_failure_do_not_claim_a_new_log_or_completion(self):
        self.make_sdk(self.root)
        args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
        lines = []
        with mock.patch.object(BUILD, "display", side_effect=lines.append), \
                mock.patch("builtins.input", side_effect=KeyboardInterrupt()):
            result = SDK.run_install(args, BUILD)
        self.assertEqual(result, 130)
        self.assertIn("SDK installation cancelled", "\n".join(lines))
        self.assertIn("Log: not created", "\n".join(lines))
        self.assertNotIn("[2/6]", "\n".join(lines))

        lines.clear()
        (self.root / "unowned.txt").write_text("keep", encoding="utf-8")
        with mock.patch.object(BUILD, "display", side_effect=lines.append):
            result = SDK.run_install(args, BUILD)
        self.assertEqual(result, 1)
        self.assertIn("Stage: Check destination and build tools", "\n".join(lines))
        self.assertIn("Log: not created", "\n".join(lines))

    def test_cleanup_failure_keeps_verified_state_in_summary(self):
        old = self.make_sdk(self.root)
        self.make_sdk(self.staged, "new")
        args = BUILD.arguments(["--install-vinc-sdk", "--sdk-root", str(self.root)])
        lines = []
        output = SDK.InstallOutput(args, lines.append)
        output.destination = self.root
        with mock.patch.object(SDK.shutil, "rmtree", side_effect=PermissionError("locked")):
            with self.assertRaises(RuntimeError) as failure:
                SDK.replace_install(self.root, self.staged, old, lambda: None, output.replacement)
        output.summary("failed", failure.exception)
        self.assertIn("New SDK installed and verified", "\n".join(lines))
        self.assertIn("old SDK cleanup failed", "\n".join(lines))
        self.assertIn("Explicit selection:", "\n".join(lines))

    def test_replacement_failure_does_not_falsely_report_restored(self):
        for scenario in ("rename-denied", "rollback-blocked"):
            with self.subTest(scenario=scenario):
                root = self.work / scenario
                staged = self.work / (scenario + "-staged")
                old = self.make_sdk(root)
                self.make_sdk(staged, "new")
                states = []
                rename = Path.rename

                def fail_rename(path, destination):
                    if path == root and (scenario == "rename-denied" or destination == staged):
                        raise PermissionError("locked")
                    return rename(path, destination)

                with mock.patch.object(Path, "rename", fail_rename):
                    with self.assertRaises((PermissionError, RuntimeError)):
                        SDK.replace_install(root, staged, old,
                                            mock.Mock(side_effect=RuntimeError("final probe failed")), states.append)

                if scenario == "rename-denied":
                    self.assertEqual(states, ["started", "unchanged"])
                    self.assertEqual(SDK.inspect_install(root), old)
                else:
                    self.assertEqual(states, ["started"])
                    backup = root.with_name("." + root.name + ".sdk-backup")
                    self.assertEqual(SDK.inspect_install(backup), old)

    def test_actual_cmake_user_registry_lookup(self):
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("CMake not installed")
        package = "vinc_registry_probe_" + uuid.uuid4().hex
        config = self.root / "lib/cmake/vinc"
        config.mkdir(parents=True)
        (config / (package + "Config.cmake")).write_text(
            "set(REGISTRY_PROBE_FOUND TRUE)\n", encoding="utf-8")
        script = self.work / "lookup.cmake"
        script.write_text("find_package(" + package + " CONFIG REQUIRED)\n"
                          "if(NOT REGISTRY_PROBE_FOUND)\n"
                          "  message(FATAL_ERROR \"wrong package\")\nendif()\n", encoding="utf-8")
        environment = dict(os.environ)
        if os.name == "nt":
            import winreg
            key_path = "Software\\Kitware\\CMake\\Packages\\" + package
            try:
                with mock.patch.object(SDK, "REGISTRY_KEY", key_path):
                    SDK.register(self.root, lambda text: None)
                    with mock.patch.object(winreg, "SetValueEx", side_effect=PermissionError("denied")):
                        with self.assertRaises(PermissionError):
                            SDK.register(self.staged, lambda text: None)
                result = subprocess.run([cmake, "-P", str(script)], env=environment,
                                        capture_output=True, text=True, timeout=30)
            finally:
                # This unique test key is not the user's actual Vinc registration.
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, key_path)
        else:
            with mock.patch.object(Path, "home", return_value=self.work):
                SDK.register(self.root, lambda text: None)
            (self.work / ".cmake/packages/vinc").rename(self.work / ".cmake/packages" / package)
            environment["HOME"] = str(self.work)
            result = subprocess.run([cmake, "-P", str(script)], env=environment,
                                    capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    @unittest.skipIf(os.name == "nt", "POSIX registry; Windows uses HKCU")
    def test_registry_update_preserves_other_entries_and_failed_write(self):
        with mock.patch.object(Path, "home", return_value=self.work):
            SDK.register(self.root, lambda text: None)
            registry = self.work / ".cmake/packages/vinc"
            entry = registry / SDK.REGISTRY_ENTRY
            before = entry.read_bytes()
            other = registry / "another-installer"
            other.write_text("keep", encoding="utf-8")
            with mock.patch("os.replace", side_effect=PermissionError("denied")):
                with self.assertRaises(PermissionError):
                    SDK.register(self.staged, lambda text: None)
            self.assertEqual(entry.read_bytes(), before)
            self.assertEqual(other.read_text(), "keep")
            self.assertEqual(len(list(registry.iterdir())), 2)


if __name__ == "__main__":
    unittest.main()
