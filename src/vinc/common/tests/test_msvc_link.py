"""Inspect the exact child argv and the lifetime of each private link copy."""

import codecs
from concurrent.futures import ThreadPoolExecutor
from contextlib import chdir
from pathlib import Path
import sys
import tempfile
from threading import Barrier
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "cmake"))
import msvc_link


class LinkResponseTests(unittest.TestCase):
    def setUp(self):
        folder = self.enterContext(tempfile.TemporaryDirectory())
        self.enterContext(chdir(folder))
        self.source = Path("CMakeFiles/app.rsp")
        self.source.parent.mkdir()
        self.raw = '"測試 SDK\\lib\\vinc.lib"  app.obj\r\n'.encode()
        self.source.write_bytes(self.raw)
        self.targets = {self.source.as_posix()}
        self.command = ["launcher", "@flags.rsp", r"C:\VS Tools\LINK.exe", "/nologo",
                        r"@CMakeFiles\app.rsp", "@CMakeFiles/other.rsp", "/out:a b.exe"]

    def test_parallel_links_preserve_order_bytes_and_failure_status(self):
        # Both invocations must still have their own copy while the other is running.
        barrier = Barrier(2, timeout=5)

        def observe(command):
            marked = Path(command[4][1:])
            self.assertFalse(marked.is_absolute())
            self.assertNotEqual(marked, self.source)
            self.assertEqual(command[:4], self.command[:4])
            self.assertEqual(command[5:], self.command[5:])
            barrier.wait()
            self.assertEqual(marked.read_bytes(), codecs.BOM_UTF8 + self.raw)
            return 1120

        with patch.object(msvc_link.subprocess, "call", side_effect=observe) as child:
            with ThreadPoolExecutor(max_workers=2) as pool:
                jobs = [pool.submit(msvc_link.link, self.command, self.targets) for _ in range(2)]
                self.assertEqual([job.result() for job in jobs], [1120, 1120])
        copies = {call.args[0][4] for call in child.call_args_list}
        self.assertEqual(len(copies), 2)
        self.assertEqual(list(self.source.parent.iterdir()), [self.source])
        self.assertEqual(self.source.read_bytes(), self.raw)

    def test_ascii_and_marked_files_are_forwarded(self):
        for data in (b"ascii.obj", codecs.BOM_UTF8 + self.raw,
                     "測試".encode("utf-16"), codecs.BOM_UTF16_BE + self.raw.decode().encode("utf-16be")):
            with self.subTest(data=data), patch.object(msvc_link.subprocess, "call") as child:
                self.source.write_bytes(data)
                msvc_link.link(self.command, self.targets)
                child.assert_called_once_with(self.command)
                self.assertEqual(self.source.read_bytes(), data)

    def test_leave_other_linkers_and_unowned_files_alone(self):
        self.source.unlink()
        for command in (["lld-link.exe", "@CMakeFiles/app.rsp"],
                        ["link.exe", "@CMakeFiles/other.rsp", "@app.rsp"],
                        ["launcher", "@CMakeFiles/app.rsp", "link.exe", "plain.obj"]):
            with self.subTest(command=command), patch.object(msvc_link.subprocess, "call") as child:
                msvc_link.link(command, self.targets)
                child.assert_called_once_with(command)

    def test_configuration_can_disable_an_existing_launcher(self):
        with patch.object(msvc_link.subprocess, "call") as child:
            msvc_link.link(["", "link.exe", "", "app.obj"], self.targets)
            child.assert_called_once_with(["link.exe", "", "app.obj"])

    def test_invalid_encoding_does_not_start_linker(self):
        self.source.write_bytes(b"\x80")
        with patch.object(msvc_link.subprocess, "call") as child:
            with self.assertRaises(UnicodeDecodeError):
                msvc_link.link(self.command, self.targets)
            child.assert_not_called()

    def test_failed_spawn_removes_copy(self):
        with patch.object(msvc_link.subprocess, "call", side_effect=OSError("spawn failed")):
            with self.assertRaises(OSError):
                msvc_link.link(self.command, self.targets)
        self.assertEqual(list(self.source.parent.iterdir()), [self.source])
        self.assertEqual(self.source.read_bytes(), self.raw)


if __name__ == "__main__":
    unittest.main()
