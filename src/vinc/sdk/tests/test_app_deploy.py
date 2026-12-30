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

    def snapshot(self, root):
        # Enumerate actual spellings. Lookup by an expected path can hide an alias.
        entries = {}
        for item in root.rglob("*"):
            name = item.relative_to(root).as_posix()
            entries[name] = (item.read_bytes(), item.stat().st_mtime_ns) if item.is_file() else None
        return entries

    def assert_update_refused(self, root, operation):
        before = self.snapshot(root)
        receipt = self.plan.with_suffix(".receipt")
        stamp = receipt.read_bytes()
        with self.assertRaises(ValueError):
            operation()
        self.assertEqual(self.snapshot(root), before)
        self.assertEqual(receipt.read_bytes(), stamp)

    def assert_unpublished(self):
        self.assertFalse(self.plan.with_suffix(".receipt").exists())
        for name in (self.exe, "runtime", app.OWNER, app.MANIFEST):
            self.assertFalse((self.out / name).exists(), name)
        self.assert_clean()

    def native_aliases(self):
        # APFS may know this Unicode 16 pair even when the interpreter does not.
        first = self.base / "\u1c89"
        second = self.base / "\u1c8a"
        first.mkdir()
        if not second.exists() or not first.samefile(second):
            self.skipTest("This filesystem distinguishes U+1C89 and U+1C8A")
        return first.name, second.name

    def test_portable_unicode_parent_collisions(self):
        for first, second in (("Caf\u00e9", "Cafe\u0301"), ("Straße", "STRASSE"),
                              ("\u0390", "\u03aa\u0301")):
            # The last pair needs normalization after full case folding.
            with self.subTest(first=first, second=second):
                self.write(self.full + f"file\t{self.script}\truntime/{first}/a\n"
                           f"file\t{self.script}\truntime/{second}/b\n")
                with self.assertRaisesRegex(ValueError, "paths collide"):
                    self.build()
                self.assert_unpublished()

    def test_consistent_unicode_rebuild_and_relocated_install(self):
        directory = "runtime/中文 空白/\u1c89"
        self.write(self.full + f"file\t{self.script}\t{directory}/a\n"
                   f"file\t{self.script}\t{directory}/b\n")
        self.build()
        before = self.snapshot(self.out)
        self.build()
        self.assertEqual(self.snapshot(self.out), before)
        self.install()
        self.installed = self.installed.rename(self.base / "搬移 App")
        installed = self.snapshot(self.installed)
        self.install()
        self.assertEqual(self.snapshot(self.installed), installed)
        for name in ("a", "b"):
            self.assertEqual(installed[f"{directory}/{name}"][0], self.script.read_bytes())

    def test_native_file_and_directory_aliases(self):
        first, second = self.native_aliases()
        other = self.base / "other"
        for kind, left, right in (("file", first, second),
                                  ("parent", first + "/a", second + "/b")):
            for content in ("version-two", "version-one"):
                with self.subTest(kind=kind, content=content):
                    # A false success in one case must not seed the next case's receipt.
                    self.out = self.base / f"{kind}-{content}"
                    self.plan = self.out.with_suffix(".plan")
                    other.write_text(content)
                    self.write(self.full + f"file\t{self.script}\truntime/{left}\n"
                               f"file\t{other}\truntime/{right}\n")
                    with self.assertRaises(ValueError):
                        self.build()
                    self.assert_unpublished()

    def check_alias_across_manifests(self, first, second):
        self.write(self.full + f"file\t{self.script}\truntime/{first}/a\n")
        self.build()
        self.install()
        self.write(self.full + f"file\t{self.script}\truntime/{second}/b\n")
        with self.subTest(destination="build"):
            self.assert_update_refused(self.out, self.build)

        # A clean build can still conflict with the independent install destination.
        with self.subTest(destination="install"):
            self.out = self.base / "Fresh"
            self.build()
            self.assert_update_refused(self.installed, self.install)

    def test_portable_alias_across_manifests(self):
        self.check_alias_across_manifests("Straße", "STRASSE")

    def test_native_alias_across_manifests(self):
        self.check_alias_across_manifests(*self.native_aliases())

    def test_missing_old_file_still_collides(self):
        first, second = self.native_aliases()
        self.write(self.full + f"file\t{self.script}\truntime/{first}\n")
        self.build()
        (self.out / "runtime" / first).unlink()
        self.write(self.full + f"file\t{self.script}\truntime/{second}\n")
        self.assert_update_refused(self.out, self.build)

    def test_native_alias_outside_previous_manifest(self):
        first, second = self.native_aliases()
        self.build()
        (self.out / "runtime" / first).write_bytes(b"local")
        self.write(self.full + f"file\t{self.script}\truntime/{second}\n")
        self.assert_update_refused(self.out, self.build)

    def test_native_alias_during_rollback_preserves_evidence(self):
        first, second = self.native_aliases()
        self.write(self.full + f"file\t{self.script}\truntime/{first}\n")
        self.build()
        for name in ("extensions/python/User/User.py", "vinc_data/my-app/params.toml"):
            path = self.out / name
            path.parent.mkdir(parents=True)
            path.write_bytes(b"preserve")
        self.script.write_text("version-two")
        self.crash("visible")
        # The same bytes under an alias do not prove the recovery record owns that spelling.
        directory = self.out / "runtime"
        (directory / first).rename(directory / "renaming").rename(directory / second)
        self.assertIn(second, os.listdir(directory))
        self.assertTrue((self.out / app.PENDING).is_file())
        self.assertTrue(any((self.out / app.WORK).iterdir()))
        self.assert_update_refused(self.out, self.build)

    def test_native_alias_in_absent_rollback_targets(self):
        first, second = self.native_aliases()
        self.write(self.full + f"file\t{self.script}\truntime/{first}\n")
        self.build()
        self.write(self.full)
        self.crash("backups")

        # Model a pending tree moved from a volume that distinguished these names.
        # Its hashed backup slots remain distinct even when neither target exists.
        pending = self.out / app.PENDING
        journal = app.read_record(pending)
        name = f"runtime/{second}"
        backup = app.stage_path(self.out, "b", name)
        backup.write_bytes(b"another version")
        journal["before"][name] = app.record(backup)
        old = app.stage_path(self.out, "b", app.MANIFEST)
        manifest = app.read_record(old)
        manifest["files"][name] = app.record(backup)
        old.write_bytes(app.encode(manifest))
        journal["before"][app.MANIFEST] = app.record(old)
        pending.write_bytes(app.encode(journal))
        self.plan.with_suffix(".receipt").write_text(app.digest(old.read_bytes()))
        for leaf in (first, second):
            self.assertFalse((self.out / "runtime" / leaf).exists())
            self.assertTrue(app.stage_path(self.out, "b", f"runtime/{leaf}").is_file())
        self.assert_update_refused(self.out, self.build)

    def test_native_alias_into_tree_source(self):
        first, second = self.native_aliases()
        source = self.base / first
        (source / "data").write_bytes(b"original")
        self.write(self.basic + f"tree\t{source}\truntime/lib\n")
        self.build()
        destination = self.base / second / "App"
        before = self.snapshot(source)
        for args in ((self.out, destination), (destination,)):
            with self.subTest(args=args):
                with self.assertRaisesRegex(ValueError, "Overlapping"):
                    app.deploy(self.plan, *args)
                self.assertEqual(self.snapshot(source), before)

    def check_interrupted_update(self, root, operation, missing):
        original = os.replace
        injected = False

        def replace(src, dst):
            nonlocal injected
            original(src, dst)
            if dst == root / self.exe and not injected:
                (root / missing).unlink()
                injected = True

        with patch.object(app.os, "replace", replace):
            self.assert_update_refused(root, operation)
        self.assertTrue(injected)

    def test_verify_visible_tree_before_commit(self):
        for missing in (self.peer, app.MANIFEST):
            for install in (False, True):
                with self.subTest(install=install, missing=missing):
                    # Start each fault with an independent, complete previous version.
                    prefix = self.base / f"{Path(missing).name}-{install}"
                    self.out = prefix / "App"
                    self.installed = prefix / "Installed"
                    self.entry.write_text("exe-v1")
                    self.script.write_text("version-one")
                    self.build()
                    if install:
                        self.install()
                    self.entry.write_text("exe-v2")
                    self.script.write_text("version-two")
                    if install:
                        self.build()
                        self.check_interrupted_update(self.installed, self.install, missing)
                    else:
                        self.check_interrupted_update(self.out, self.build, missing)

    def test_crash_during_name_probe(self):
        self.crash("probe")
        probe = self.out / app.WORK / app.PROBE
        entry, = probe.iterdir()
        self.assertEqual(entry.read_bytes(), b"")
        self.assertTrue((self.out / app.PENDING).is_file())
        unknown = entry.rename(probe / "unrelated")
        before = self.snapshot(self.out)
        with self.assertRaisesRegex(ValueError, "Unknown name probe"):
            self.build()
        self.assertEqual(self.snapshot(self.out), before)
        unknown.rename(entry)
        self.build()
        self.assert_clean()
        self.assertEqual((self.out / self.peer).read_text(), "version-one")

    def test_crash_probing_missing_old_file(self):
        self.write(self.full + f"file\t{self.script}\truntime/a\n")
        self.build()
        (self.out / "runtime/a").unlink()
        self.write(self.full + f"file\t{self.script}\truntime/b\n")
        self.crash("probe")
        self.assertTrue((self.out / app.WORK / app.PROBE / "a").is_file())
        self.build()
        self.assert_clean()
        self.assertFalse((self.out / "runtime/a").exists())
        self.assertEqual((self.out / "runtime/b").read_bytes(), self.script.read_bytes())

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

    def directory_link(self, link, target):
        try:
            link.symlink_to(target, target_is_directory=True)
        except OSError:
            if os.name != "nt":
                raise
            subprocess.run(["cmd", "/d", "/c", "mklink", "/J", str(link), str(target)], check=True, timeout=10)
            self.addCleanup(link.rmdir)
        else:
            self.addCleanup(link.unlink)

    def test_link_never_traversed(self):
        self.build()
        self.directory_link(self.out / "runtime/redirect", self.base)
        with self.assertRaisesRegex(ValueError, "link|junction"):
            self.build()
        self.assertTrue(self.plan.is_file())

    def test_preflight_reports_plan_and_output_independently(self):
        target = self.base / "real"
        target.mkdir()
        build_link = self.base / "build link"
        output_link = self.base / "output link"
        self.directory_link(build_link, target)
        self.directory_link(output_link, target)
        for bad_plan, bad_output in ((True, False), (False, True), (True, True)):
            with self.subTest(plan=bad_plan, output=bad_output):
                plan = build_link / "$<CONFIG>/deployment.plan" if bad_plan else self.plan
                output = output_link / "custom-$<CONFIG>/App" if bad_output else self.out
                with self.assertRaises(ValueError) as failure:
                    app.preflight("Fixture", plan, output)
                message = str(failure.exception)
                self.assertIn("Fixture", message)
                self.assertIn("upgrade CMake", message)
                self.assertEqual("Build plan" in message, bad_plan)
                self.assertEqual("App output" in message, bad_output)
                self.assertEqual("Choose a new build directory" in message, bad_plan)
                self.assertEqual("Choose an App output directory" in message, bad_output)
                for invalid, path, link in ((bad_plan, plan, build_link), (bad_output, output, output_link)):
                    if invalid:
                        self.assertIn(str(path), message)
                        self.assertIn(f"Refusing link or junction: {link}", message)
        self.assertEqual(list(target.iterdir()), [])
        self.assertFalse(self.out.exists())

    def test_preflight_checks_only_known_components(self):
        self.out.mkdir()
        # A mounted ancestor is legal. A component containing CONFIG might
        # expand to a different name, even if its literal prefix is a file.
        (self.out / "custom-").touch()
        before = self.snapshot(self.base)
        with patch.object(app, "MOUNTS", {str(self.out)}):
            plan = self.out / "$<CONFIG>/deployment.plan"
            app.preflight("App", plan, self.out / "custom-$<CONFIG>/App")
            with self.assertRaisesRegex(ValueError, "mount point"):
                app.preflight("App", self.plan, self.out)
        with self.assertRaisesRegex(ValueError, "Build plan"):
            app.preflight("App", self.out, self.installed)
        with self.assertRaisesRegex(ValueError, "App output"):
            app.preflight("App", self.plan, self.entry)
        self.assertEqual(self.snapshot(self.base), before)

    def test_preflight_does_not_publish_or_recover(self):
        command = [sys.executable, "-B", app.__file__, "--preflight", "App",
                   "--plan", self.plan, "--output", self.out]
        before = self.snapshot(self.base)
        subprocess.run(command, check=True, timeout=10)
        result = subprocess.run([*command, "--install", self.installed], capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(self.snapshot(self.base), before)

        self.build()
        self.entry.write_text("changed")
        self.crash("visible")
        self.assertTrue((self.out / app.PENDING).is_file())
        pending = self.snapshot(self.base)
        with patch.object(app, "lock", side_effect=AssertionError("Preflight took a deployment lock")):
            app.preflight("App", self.plan, self.out)
        self.assertEqual(self.snapshot(self.base), pending)

    def test_build_and_install_recheck_links_after_preflight(self):
        self.build()
        self.install()
        app.preflight("App", self.plan, self.out)
        # Install must inspect its late prefix even with a valid sealed build.
        for path, action in ((self.installed, self.install), (self.out, self.build)):
            with self.subTest(path=path):
                target = path.rename(path.with_name("original " + path.name))
                self.directory_link(path, target)
                before = self.snapshot(target)
                with self.assertRaisesRegex(ValueError, "link or junction"):
                    action()
                self.assertEqual(self.snapshot(target), before)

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
if phase == 'backups':
    app.change_dirs = lambda *args: os._exit(73)
if phase == 'probe':
    original_touch = Path.touch
    def touch(path, *args, **kwargs):
        original_touch(path, *args, **kwargs)
        if path.parent == out / app.WORK / app.PROBE:
            os._exit(73)
    Path.touch = touch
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
