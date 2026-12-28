"""Build an independent client. The Windows wheel includes a C ABI DLL."""

import os
from pathlib import Path
import re
import shutil
import struct
import sysconfig

from setuptools import setup
from setuptools.command.bdist_wheel import bdist_wheel
from setuptools.command.build_py import build_py

HERE = Path(__file__).resolve().parent
TRANSPORT = "vinc_control_socket.dll"
WINDOWS_MACHINES = {"win32": 0x014C, "win-amd64": 0x8664, "win-arm64": 0xAA64}
IMAGE_FILE_DLL = 0x2000

# The SDK copy is self-contained. Only a source checkout reads the repository
# materials; neither build path requires the App, CMake, or a Git checkout.
if any((HERE / name).exists() for name in ("VERSION", "LICENSE", "NOTICE")):
    LICENSE_ROOT = HERE
    VERSION_FILE = HERE / "VERSION"
else:
    LICENSE_ROOT = HERE.parent.parent
    VERSION_FILE = LICENSE_ROOT / "src" / "VERSION"


def release_version() -> str:
    version = VERSION_FILE.read_text(encoding="ascii").strip()
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
        raise RuntimeError(f"Expected a major.minor.patch release in {VERSION_FILE}")
    return version


def check_transport(path: Path) -> None:
    # Compare with the Python process architecture, not the host OS. Read the
    # PE/COFF header without executing code from a supplied transport library.
    platform = sysconfig.get_platform()
    if platform not in WINDOWS_MACHINES:
        raise RuntimeError(f"Unsupported Windows Python platform: {platform}")
    with path.open("rb") as source:
        header = source.read(64)
        if len(header) != 64 or header[:2] != b"MZ":
            raise RuntimeError(f"Invalid Windows transport image: {path}")
        source.seek(struct.unpack_from("<I", header, 60)[0])
        coff = source.read(24)
    if len(coff) != 24 or coff[:4] != b"PE\0\0":
        raise RuntimeError(f"Invalid Windows transport signature: {path}")
    machine = struct.unpack_from("<H", coff, 4)[0]
    characteristics = struct.unpack_from("<H", coff, 22)[0]
    if not (characteristics & IMAGE_FILE_DLL):
        raise RuntimeError(f"Expected a Windows transport DLL: {path}")
    if machine != WINDOWS_MACHINES[platform]:
        raise RuntimeError(f"Transport DLL machine 0x{machine:04x} does not match {platform} Python: {path}")


class BuildClient(build_py):
    def run(self):
        super().run()
        target = Path(self.build_lib) / "vinc_pytools"
        if os.name == "nt":
            source = Path(os.environ.get("VINC_CONTROL_TRANSPORT", HERE / "vinc_pytools" / TRANSPORT))
            if not source.is_absolute() or not source.is_file():
                raise RuntimeError(f"Set VINC_CONTROL_TRANSPORT to the absolute path of {TRANSPORT}")
            check_transport(source)
            shutil.copyfile(source, target / TRANSPORT)

        for name in ("LICENSE", "NOTICE"):
            shutil.copyfile(LICENSE_ROOT / name, target / name)


class ClientWheel(bdist_wheel):
    def finalize_options(self):
        super().finalize_options()
        self.root_is_pure = os.name != "nt"

    def get_tag(self):
        # The private DLL uses ctypes, so it has no CPython minor-version ABI.
        _, _, platform = super().get_tag()
        if os.name == "nt" and platform != sysconfig.get_platform().replace("-", "_"):
            raise RuntimeError(f"Wheel platform {platform} does not match the build interpreter")
        return "py3", "none", platform


setup(version=release_version(), cmdclass={"build_py": BuildClient, "bdist_wheel": ClientWheel})
