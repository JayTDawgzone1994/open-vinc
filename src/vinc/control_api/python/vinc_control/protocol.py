"""The synchronous, one-request-at-a-time subset used by the Control client."""

from __future__ import annotations

import json
import math
from threading import Lock
from typing import Any

from .transport import Stream, remaining

MAX_REQUEST = 64 * 1024
MAX_REPLY = 128 * 1024
READ_CHUNK = 8192
Object = dict[str, Any]


class ControlError(Exception):
    """Base class for Control errors. OS and local input errors keep their Python types."""


class ProtocolError(ControlError):
    """Invalid, unsupported or mismatched Control data."""


class RequestError(ControlError):
    """The server returned a JSON-RPC error, distinct from a failed operation."""

    def __init__(self, error: Object):
        self.error = error
        self.code = error["code"]
        self.reason = error["data"]["reason"]
        self.retryable = error["data"]["retryable"]
        super().__init__(error["message"])


class Unconfirmed(ControlError):
    """Check the same operation on the same App generation before deciding what to do."""

    def __init__(self, app_instance_id: str, operation_id: str):
        self.app_instance_id = app_instance_id
        self.operation_id = operation_id
        super().__init__(f"Result unconfirmed for App {app_instance_id}, operation {operation_id}")


def _object(pairs: list[tuple[str, Any]]) -> Object:
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ProtocolError("Duplicate JSON key")
    return obj


def _finite(text: str) -> float:
    number = float(text)
    if not math.isfinite(number):
        raise ProtocolError("Non-finite JSON number")
    return number


def decode(data: bytes) -> Object:
    try:
        obj = json.loads(data.decode("utf-8"), object_pairs_hook=_object,
                         parse_constant=_finite, parse_float=_finite)
    except (ValueError, RecursionError) as exc:
        raise ProtocolError("Invalid UTF-8 JSON") from exc
    if not isinstance(obj, dict):
        raise ProtocolError("Expected a JSON object")
    return obj


def _result(data: bytes, request_id: int) -> Object:
    obj = decode(data)
    if (obj.get("jsonrpc") != "2.0" or type(obj.get("id")) is not int
            or obj["id"] != request_id or ("result" in obj) == ("error" in obj)):
        raise ProtocolError("Invalid or mismatched JSON-RPC response")

    if "error" in obj:
        error = obj["error"]
        if (not isinstance(error, dict) or type(error.get("code")) is not int
                or not isinstance(error.get("message"), str)
                or not isinstance(error.get("data"), dict)
                or not isinstance(error["data"].get("reason"), str)
                or type(error["data"].get("retryable")) is not bool):
            raise ProtocolError("Invalid JSON-RPC error")
        raise RequestError(error)

    if not isinstance(obj["result"], dict):
        raise ProtocolError("Expected a result object")
    return obj["result"]


class Connection:
    def __init__(self, stream: Stream):
        self._stream = stream
        self._lock = Lock()
        self._closed = False
        self._request_id = 0

    def close(self) -> None:
        with self._lock:
            self._close()

    def _close(self) -> None:
        if not self._closed:
            self._closed = True
            self._stream.close()

    def _read(self, deadline: float) -> bytes:
        data = bytearray()
        while len(data) <= MAX_REPLY:
            part = self._stream.recv(min(READ_CHUNK, MAX_REPLY + 1 - len(data)), deadline)
            if not part:
                raise ConnectionError("Control Socket closed before a complete response")
            data.extend(part)
            if b"\n" in part:
                # One outstanding request and no events. Extra output is uncorrelated.
                if part.index(b"\n") != len(part) - 1:
                    raise ProtocolError("Unexpected data after response")
                return bytes(data[:-1])
        raise ProtocolError("Control response too long")

    def exchange(self, method: str, params: Object, deadline: float) -> Object:
        if not self._lock.acquire(timeout=remaining(deadline)):
            raise TimeoutError("Control connection is busy")
        try:
            if self._closed:
                raise ConnectionError("Control connection closed")
            self._request_id += 1
            obj = {"jsonrpc": "2.0", "id": self._request_id, "method": method, "params": params}
            data = json.dumps(obj, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")
            if len(data) > MAX_REQUEST:
                raise ValueError("Control request too long")

            # Before this point the caller knows no bytes were sent. Any ambiguity after
            # send starts invalidates the stream, so a late reply cannot reach a new call.
            remaining(deadline)
            try:
                self._stream.sendall(data + b"\n", deadline)
                return _result(self._read(deadline), self._request_id)
            except RequestError as exc:
                if "operationId" in params and exc.error["data"].get("outcomeUnknown") is True:
                    raise Unconfirmed(params["appInstanceId"], params["operationId"]) from exc
                raise
            except (OSError, ProtocolError) as exc:
                self._close()
                if "operationId" in params:
                    raise Unconfirmed(params["appInstanceId"], params["operationId"]) from exc
                raise
        finally:
            self._lock.release()
