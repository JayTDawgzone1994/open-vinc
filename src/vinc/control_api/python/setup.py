"""Build an independent client. The Windows wheel includes a C ABI DLL."""

import os
from pathlib import Path
import shutil

from setuptools import setup
from setuptools.command.bdist_wheel import bdist_wheel
from setuptools.command.build_py import build_py

HERE = Path(__file__).resolve().parent
TRANSPORT = "vinc_control_socket.dll"


class BuildClient(build_py):
    def run(self):
        super().run()
        target = Path(self.build_lib) / "vinc_control"
        if os.name == "nt":
            source = Path(os.environ.get("VINC_CONTROL_TRANSPORT", HERE / "vinc_control" / TRANSPORT))
            if not source.is_absolute() or not source.is_file():
                raise RuntimeError(f"Set VINC_CONTROL_TRANSPORT to the absolute path of {TRANSPORT}")
            shutil.copyfile(source, target / TRANSPORT)

        # SDK installations stage these beside pyproject.toml. A source checkout
        # owns one copy at the repository root.
        root = HERE if (HERE / "LICENSE").is_file() else HERE.parents[3]
        for name in ("LICENSE", "NOTICE"):
            shutil.copyfile(root / name, target / name)


class ClientWheel(bdist_wheel):
    def finalize_options(self):
        super().finalize_options()
        self.root_is_pure = os.name != "nt"

    def get_tag(self):
        # The private DLL uses ctypes, so it has no CPython minor-version ABI.
        _, _, platform = super().get_tag()
        return "py3", "none", platform


setup(cmdclass={"build_py": BuildClient, "bdist_wheel": ClientWheel})
