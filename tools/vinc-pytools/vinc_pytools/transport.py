"""Bounded AF_UNIX stream I/O for Python and the optional OSAL shared library."""

from __future__ import annotations

import ctypes
import math
import os
from pathlib import Path
import socket
import time
from typing import Protocol

from .errors import ControlError


class Stream(Protocol):
    def sendall(self, data: bytes, deadline: float) -> None: ...
    def recv(self, size: int, deadline: float) -> bytes: ...
    def close(self) -> None: ...


def deadline_after(timeout: float) -> float:
    if not math.isfinite(timeout) or not 0 < timeout <= 86400:
        raise ValueError("timeout must be positive and at most 24 hours")
    return time.monotonic() + timeout


def remaining(deadline: float) -> float:
    seconds = deadline - time.monotonic()
    if seconds <= 0:
        raise ControlError("Control request deadline expired", reason="timeout")
    return seconds


class _LocalSocket:
    def __init__(self, path: bytes, deadline: float):
        self._socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            self._socket.settimeout(remaining(deadline))
            self._socket.connect(path)
        except BaseException:
            self.close()
            raise

    def sendall(self, data: bytes, deadline: float) -> None:
        self._socket.settimeout(remaining(deadline))
        self._socket.sendall(data)

    def recv(self, size: int, deadline: float) -> bytes:
        self._socket.settimeout(remaining(deadline))
        return self._socket.recv(size)

    def close(self) -> None:
        self._socket.close()


def _milliseconds(deadline: float) -> int:
    return math.ceil(1000 * remaining(deadline))


class _OsalSocket:
    def __init__(self, library: Path, path: bytes, deadline: float):
        if not library.is_absolute():
            raise ControlError("VINC_CONTROL_TRANSPORT must be an absolute path", reason="transport_unavailable")
        try:
            self._lib = ctypes.CDLL(str(library))
            self._bind_functions()
        except (OSError, AttributeError) as exc:
            raise ControlError("Cannot load the Control transport. Check the DLL and Python architecture.",
                               reason="transport_unavailable") from exc

        self._handle = self._lib.vinc_control_connect(path, _milliseconds(deadline))
        if not self._handle:
            remaining(deadline)
            raise ConnectionError("OSAL could not connect to the Control Socket")

    def _bind_functions(self) -> None:
        ptr = ctypes.c_void_p
        size = ctypes.c_uint32
        self._lib.vinc_control_connect.argtypes = [ctypes.c_char_p, size]
        self._lib.vinc_control_connect.restype = ptr
        for function in (self._lib.vinc_control_send, self._lib.vinc_control_recv):
            function.argtypes = [ptr, ptr, size, size]
            function.restype = ctypes.c_int
        self._lib.vinc_control_close.argtypes = [ptr]
        self._lib.vinc_control_close.restype = None

    def sendall(self, data: bytes, deadline: float) -> None:
        count = self._lib.vinc_control_send(self._handle, data, len(data), _milliseconds(deadline))
        if count == -2:
            raise TimeoutError("Control Socket write timed out")
        if count != len(data):
            raise ConnectionError("Incomplete Control Socket write")

    def recv(self, size: int, deadline: float) -> bytes:
        buffer = ctypes.create_string_buffer(size)
        count = self._lib.vinc_control_recv(self._handle, buffer, size, _milliseconds(deadline))
        if count == -2:
            raise TimeoutError("Control Socket read timed out")
        if count < 0 or count > size:
            raise ConnectionError("Control Socket read failed")
        return buffer.raw[:count]

    def close(self) -> None:
        if self._handle:
            self._lib.vinc_control_close(self._handle)
            self._handle = None


def open_stream(endpoint: str, deadline: float) -> Stream:
    """Connect once. Reject abstract endpoints and never fall back to TCP."""
    if not Path(endpoint).is_absolute() or "\0" in endpoint:
        raise ValueError("Expected an absolute local endpoint")
    path = endpoint.encode("utf-8")
    override = os.environ.get("VINC_CONTROL_TRANSPORT")
    if override:
        return _OsalSocket(Path(override), path, deadline)
    if hasattr(socket, "AF_UNIX"):
        return _LocalSocket(path, deadline)
    library = Path(__file__).with_name("vinc_control_socket.dll").resolve()
    if not library.is_file():
        raise ControlError("Python lacks AF_UNIX. Install vinc-pytools with vinc_control_socket.dll "
                           "or set VINC_CONTROL_TRANSPORT to its absolute path.",
                           reason="transport_unavailable")
    return _OsalSocket(library, path, deadline)
