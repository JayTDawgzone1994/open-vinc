"""Deployment contract. Only synthetic, private App roots are mutated here."""
import concurrent.futures
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

DEPLOY = Path(__file__).resolve().parents[1] / "deploy"
sys.path.insert(0, str(DEPLOY))
import app_deploy as app


class AppDeployment(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name).resolve() / "空白 Test"
        self.base.mkdir()
        self.out = self.base / "App"
        self.installed = self.base / "Moved"
        self.plan = self.base / "deployment.plan"
        self.exe = "App.exe" if os.name == "nt" else "App"
        self.entry = self.base / "internal"
        self.entry.write_text("exe-v1")
        self.entry.chmod(0o755)
        self.script = self.base / "Peer.py"
        self.script.write_text("version-one")
        self.peer = "runtime/modules/python/Peer/Peer.py"
        self.basic = (f"VINC-PLAN-2\tApp\tmy-app\tRelease\t{self.exe}\n"
                      f"file\t{self.entry}\t{self.exe}\n")
        self.full = self.basic + f"file\t{self.script}\t{self.peer}\n"
        self.write(self.full)

    def write(self, value):
        self.plan.write_text(value, encoding="utf-8")

    def build(self):
        app.deploy(self.plan, self.out)

    def install(self):
        app.deploy(self.plan, self.out, self.installed)

    def assert_clean(self):
        for name in (app.PENDING, app.CLEANUP, app.WORK):
            self.assertFalse((self.out / name).exists())

    def test_sealed_install_rebuild_and_relink(self):
        self.build()
        self.assert_clean()
        times = {file: file.stat().st_mtime_ns for file in self.out.rglob("*") if file.is_file()}
        self.build()
        for file in times:
            self.assertEqual(times[file], file.stat().st_mtime_ns)
        self.script.write_text("next")
        self.install()
        self.assertEqual((self.installed / self.peer).read_text(), "version-one")
        self.entry.write_text("exe-v2")
        self.build()
        self.install()
        self.assertEqual((self.installed / self.peer).read_text(), "next")
        self.assertEqual((self.installed / self.exe).read_text(), "exe-v2")
        self.assertEqual((self.installed / app.MANIFEST).read_bytes(), (self.out / app.MANIFEST).read_bytes())
        self.script.unlink()
        self.install()
        self.write(self.basic)
        with self.assertRaisesRegex(ValueError, "Rebuild"):
            self.install()

    def test_only_manage_owned_tree(self):
        self.build()
        protected = ["vinc_data/my-app/params.toml", "extensions/python/User/User.py",
                     "extensions/python/User/__pycache__/User.pyc", "tool", "licenses/LICENSE"]
        for name in protected:
            path = self.out / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("local")
        self.install()
        for name in protected:
            self.assertFalse((self.installed / name).exists())
        extra = self.out / "runtime/manual"
        extra.write_text("retired")
        (self.out / "runtime/orphan/sub").mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, "Unexpected App file"):
            self.install()
        (self.out / self.peer).unlink()
        with self.assertRaisesRegex(ValueError, "Peer.py"):
            self.install()
        self.build()
        self.assertFalse(extra.exists())
        self.assertFalse((self.out / "runtime/orphan").exists())
        (self.out / self.exe).write_text("tampered")
        with self.assertRaisesRegex(ValueError, "Rebuild"):
            self.install()
        self.write(self.basic)
        self.build()
        self.install()
        self.assertFalse((self.out / "runtime").exists())
        self.assertFalse((self.installed / "runtime").exists())
        for name in protected:
            self.assertEqual((self.out / name).read_text(), "local")

    def test_never_adopt_or_cross_identity(self):
        self.out.mkdir()
        for name in (self.exe, "runtime", app.MANIFEST, app.OWNER, ".vinc-app-pending.tmp"):
            unexpected = self.out / name
            unexpected.write_text("unknown")
            with self.assertRaises(ValueError):
                self.build()
            self.assertEqual(unexpected.read_text(), "unknown")
            unexpected.unlink()
        self.build()
        self.write(self.full.replace("my-app", "another"))
        with self.assertRaisesRegex(ValueError, "belongs to another App"):
            self.build()

    def test_foreign_recovery_cannot_retire_another_instances_files(self):
        self.write(self.basic)
        self.build()
        self.write(self.full)
        self.crash("visible")
        self.write(self.full.replace("my-app", "another"))
        app.deploy(self.plan, self.installed)
        self.write(self.full)
        shutil.copyfile(self.out / app.PENDING, self.installed / app.PENDING)
        with self.assertRaisesRegex(ValueError, "another App"):
            app.deploy(self.plan, self.installed)
        self.assertEqual((self.installed / self.peer).read_text(), "version-one")
        self.assertTrue((self.installed / app.PENDING).exists())

    def test_install_into_source_tree(self):
        source = self.base / "library"
        source.mkdir()
        (source / "init.tcl").touch()
        self.write(self.basic + f"tree\t{source}\truntime/lib/tcl\n")
        self.build()
        with self.assertRaisesRegex(ValueError, "Overlapping"):
            app.deploy(self.plan, self.out, source / "Package")
        self.assertFalse((source / "Package").exists())
        source.rename(self.base / "hidden")
        self.install()
        self.assertTrue((self.installed / "runtime/lib/tcl/init.tcl").is_file())

    def test_unsealed_empty_directory(self):
        self.build()
        extra = self.out / "runtime/modules/python/Ghost"
        extra.mkdir()
        with self.assertRaisesRegex(ValueError, "directory"):
            self.install()
        self.build()
        self.assertFalse(extra.exists())
        self.install()

    def test_incomplete_ui_index(self):
        ui = self.base / "ui"
        (ui / "app").mkdir(parents=True)
        (ui / "plugins").mkdir()
        (ui / "app/index.html").write_bytes(b"entry")
        (ui / "app/bundle.js").write_bytes(b"script")
        index = ui / "sdk-ui.sha256"
        self.write(self.basic + f"ui\t{ui}\truntime/ui\n")
        index.write_text(app.digest(b"entry") + " app/index.html\n")
        with self.assertRaisesRegex(ValueError, "UI"):
            self.build()
        self.assertFalse((self.out / self.exe).exists())
        with index.open("a") as stream:
            stream.write(app.digest(b"script") + " app/bundle.js\n")
        self.build()
        self.assertTrue((self.out / "runtime/ui/app/bundle.js").is_file())

    def test_escape_file_directory_and_case_are_preflight_errors(self):
        self.build()
        before = (self.out / app.MANIFEST).read_bytes()
        self.entry.write_text("next")
        for name in ("runtime/../../file", "runtime/a:b", "runtime/CON", "/tmp/test", "runtime//b",
                     "runtime/.","runtime/a. ", "runtime/a\\b", "vinc_data/params", "extensions/new",
                     "runtime/Modules/a", "runtime/modules", self.peer + "/another", self.peer):
            self.write(self.full + f"file\t{self.script}\t{name}\n")
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.build()
        self.write(self.full)
        target = self.out / self.peer
        target.unlink()
        target.mkdir()
        (target / "keep").touch()
        with self.assertRaisesRegex(ValueError, "collide"):
            self.build()
        self.assertFalse((target / "Peer.py").exists())
        self.assertTrue((target / "keep").exists())
        self.assertEqual((self.out / self.exe).read_text(), "exe-v1")
        self.assertEqual((self.out / app.MANIFEST).read_bytes(), before)

    def test_manifest_cannot_grant_ownership(self):
        self.build()
        other = self.out / "extensions/unrelated"
        other.parent.mkdir()
        other.write_text("private")
        path = self.out / app.MANIFEST
        record = json.loads(path.read_bytes())
        record["files"]["extensions/unrelated"] = app.record(other)
        path.write_bytes(app.encode(record))
        self.plan.with_suffix(".receipt").write_text(app.digest(path.read_bytes()))
        for action in (self.install, self.build):
            with self.assertRaisesRegex(ValueError, "Invalid managed"):
                action()
        self.assertEqual(other.read_text(), "private")

    def test_unsupported_overlap_and_mount(self):
        with self.assertRaisesRegex(ValueError, "Overlapping"):
            app.deploy(self.plan, self.base)
        self.build()
        with self.assertRaisesRegex(ValueError, "Overlapping"):
            app.deploy(self.plan, self.out, self.out / "package")
        with patch.object(app, "MOUNTS", {str(self.out / "runtime/modules")}):
            with self.assertRaisesRegex(ValueError, "mount"):
                self.build()

    def test_nested_destination_is_not_adopted(self):
        self.build()
        for marker in (app.OWNER, app.PENDING, ".vinc-sdk-install.json", "lib/cmake/vinc/profile.txt"):
            header = self.installed / marker
            header.parent.mkdir(exist_ok=True, parents=True)
            header.write_text("unrelated installation")
            with self.assertRaisesRegex(ValueError, "inside"):
                app.deploy(self.plan, self.out, self.installed / "runtime/Other")
            self.assertFalse((self.installed / "runtime").exists())
            header.unlink()

    def test_link_never_traversed(self):
        self.build()
        link = self.out / "runtime/redirect"
        try:
            link.symlink_to(self.base, target_is_directory=True)
        except OSError as error:
            if os.name != "nt":
                raise
            subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(self.base)], check=True, timeout=10)
        try:
            with self.assertRaisesRegex(ValueError, "link|junction"):
                self.build()
            self.assertTrue(self.plan.is_file())
        finally:
            if link.is_symlink():
                link.unlink()
            else:
                link.rmdir()

    def test_same_destination(self):
        command = [sys.executable, "-B", app.__file__, "--plan", self.plan, "--output", self.out]
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            for result in pool.map(lambda _: subprocess.run(command, timeout=35), range(4)):
                self.assertEqual(result.returncode, 0)
        self.install()
        self.assert_clean()

    def test_new_selection_after_partial_failure(self):
        original = os.replace

        def replace(src, dst):
            original(src, dst)
            if dst == self.out / self.peer:
                raise OSError("forced failure after Peer.py")

        with patch.object(app.os, "replace", replace), self.assertRaisesRegex(OSError, "forced"):
            self.build()
        self.write(self.basic)
        self.build()
        self.assertFalse((self.out / self.peer).exists())
        self.assert_clean()

    def test_first_deploy_stage_failure(self):
        with patch.object(shutil, "copyfile", side_effect=OSError("full")), self.assertRaises(OSError):
            self.build()
        self.assertFalse((self.out / self.exe).exists())
        self.assert_clean()
        self.build()

    @unittest.skipUnless(os.name == "nt", "Windows executable sharing")
    def test_locked_entry(self):
        self.build()
        self.script.write_text("new")
        with (self.out / self.exe).open("rb"), self.assertRaises(PermissionError):
            self.build()
        self.assertEqual((self.out / self.peer).read_text(), "version-one")
        self.assert_clean()

    def crash(self, phase):
        # Real process death bypasses finally blocks and exception cleanup.
        code = """
import os, sys, app_deploy as app
from pathlib import Path
phase = sys.argv[1]
plan, out = map(Path, sys.argv[2:])
exe = out / app.read_plan(plan)[0]
original = os.replace
def replace(src, dst):
    original(src, dst)
    if ((phase == 'withdraw' and src == exe)
        or (phase == 'resource' and dst.name == 'Peer.py')
        or (phase == 'visible' and dst == exe)
        or (phase == 'committed' and dst == out / app.CLEANUP)):
        os._exit(73)
os.replace = replace
app.deploy(plan, out)
"""
        result = subprocess.run([sys.executable, "-B", "-c", code, phase, self.plan, self.out],
                                cwd=DEPLOY, timeout=15)
        self.assertEqual(result.returncode, 73)

    def test_crash_recovery_and_changed_selection(self):
        self.build()
        for phase in ("withdraw", "resource", "visible", "committed"):
            self.entry.write_text(phase)
            self.script.write_text(phase)
            self.crash(phase)
            if phase == "committed":
                self.assertFalse((self.out / app.PENDING).exists())
                self.assertEqual((self.out / self.exe).read_text(), phase)
            else:
                self.assertTrue((self.out / app.PENDING).exists())
            self.write(self.basic)
            self.build()
            self.assertFalse((self.out / self.peer).exists())
            self.assert_clean()
            self.write(self.full)
            self.build()

    def test_killed_during_rollback(self):
        self.build()
        self.entry.write_text("new")
        self.script.write_text("new")
        self.crash("visible")
        self.crash("resource")
        self.install()
        self.assertEqual((self.installed / self.exe).read_text(), "exe-v1")
        self.assertEqual((self.installed / self.peer).read_text(), "version-one")
        self.assert_clean()


if __name__ == "__main__":
    unittest.main()
