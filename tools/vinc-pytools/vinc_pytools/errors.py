"""Stable error reasons for management clients and the command-line adapter."""

from __future__ import annotations

from typing import Any


class ControlError(Exception):
    """A local or remote control failure. Display text is not a decision key."""

    def __init__(self, message: str, *, reason: str):
        self.reason = reason
        super().__init__(message)


class ProtocolError(ControlError):
    """Invalid, unsupported or mismatched Control data."""

    def __init__(self, message: str, *, reason: str = "invalid_response"):
        super().__init__(message, reason=reason)


class RequestError(ControlError):
    """The server rejected a request. This differs from a failed operation."""

    def __init__(self, error: dict[str, Any]):
        self.error = error
        self.code = error["code"]
        self.retryable = error["data"]["retryable"]
        super().__init__(error["message"], reason=error["data"]["reason"])


class Unconfirmed(ControlError):
    """Check this operation on this App generation. Do not replay the write."""

    def __init__(self, app_instance_id: str, operation_id: str):
        self.app_instance_id = app_instance_id
        self.operation_id = operation_id
        super().__init__(f"Result unconfirmed for App {app_instance_id}, operation {operation_id}",
                         reason="unconfirmed")
