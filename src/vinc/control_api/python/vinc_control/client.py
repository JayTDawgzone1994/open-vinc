"""Connect to a running Open-VINC App without using its Shell or Python runtime."""

from __future__ import annotations

from collections.abc import Iterator, Sequence
from dataclasses import dataclass
import os
from pathlib import Path
import re
import tempfile
import time
import uuid

from .protocol import Connection, ControlError, Object, ProtocolError, RequestError, Unconfirmed, decode
from .transport import deadline_after, open_stream, remaining

DEFAULT_TIMEOUT = 5.0
DEFAULT_WAIT = 30.0
POLL_SECONDS = 0.05
MAX_ANNOUNCEMENT = 8192
APP_NAME = re.compile(r"[a-z0-9_-]{1,48}")
API_VERSION = re.compile(r"1\.[0-9]+")
PENDING = ("accepted", "running")
FINAL = ("succeeded", "failed", "outcome_unknown")


def _directory() -> Path:
    if os.name == "nt":
        # Match temp_directory_path. TMPDIR can point to a different tree on Windows.
        temp = os.environ.get("TMP") or os.environ.get("TEMP") or tempfile.gettempdir()
        return Path(temp).absolute() / "open-vinc-state" / "control"
    home = Path(os.environ.get("HOME", ""))
    if not home.is_absolute():
        raise OSError("Control discovery requires an absolute HOME")
    return home / ".open-vinc-state" / "control"


def _announcement(name: str) -> Object:
    if not APP_NAME.fullmatch(name):
        raise ValueError("Invalid App name")
    path = _directory() / f"app-{name}.json"
    if path.is_symlink() or not path.is_file():
        raise FileNotFoundError(f"No Control announcement for {name}")
    with path.open("rb") as source:
        data = source.read(MAX_ANNOUNCEMENT + 1)
    if len(data) > MAX_ANNOUNCEMENT:
        raise ProtocolError("Control announcement too long")

    record = decode(data)
    for key in ("appInstanceId", "apiVersion", "endpoint", "pid"):
        if not isinstance(record.get(key), str) or not record[key]:
            raise ProtocolError(f"Invalid Control announcement field {key}")
    if (record.get("name") != name or record.get("transport") != "local"
            or not API_VERSION.fullmatch(record["apiVersion"])):
        raise ProtocolError("Unsupported or mismatched Control announcement")
    return record


def connect(name: str, *, app_instance_id: str | None = None, timeout: float = DEFAULT_TIMEOUT) -> App:
    """Connect once. Pass the recorded App ID when following up an earlier operation."""
    deadline = deadline_after(timeout)
    record = _announcement(name)
    if app_instance_id is not None and app_instance_id != record["appInstanceId"]:
        raise ProtocolError("App generation changed")

    connection = Connection(open_stream(record["endpoint"], deadline))
    try:
        info = connection.exchange("control.discover", {}, deadline)
        if any(info.get(key) != record[key] for key in ("name", "appInstanceId", "apiVersion")):
            raise ProtocolError("Control listener does not match announcement")
        methods = info.get("methods")
        if (not isinstance(methods, list) or "control.discover" not in methods
                or not all(isinstance(method, str) for method in methods)):
            raise ProtocolError("Invalid Control method list")
        return App(connection, info, timeout)
    except BaseException:
        connection.close()
        raise


def discover(*, timeout: float = DEFAULT_TIMEOUT) -> Iterator[Object]:
    """Yield handshakes for live Apps. timeout is per endpoint. Ignore stale files."""
    deadline_after(timeout)
    for path in sorted(_directory().glob("app-*.json")):
        name = path.stem.removeprefix("app-")
        try:
            with connect(name, timeout=timeout) as app:
                info = app.discovery
        except (ControlError, OSError, ValueError):
            continue
        yield info


def _args(values: Sequence[str]) -> list[str]:
    if isinstance(values, str) or not all(isinstance(value, str) for value in values):
        raise TypeError("Pass a sequence of string arguments")
    return list(values)


@dataclass(frozen=True)
class Operation:
    """One progress snapshot. A failed command still has a useful result."""

    _app: App
    operation_id: str
    state: str
    mid: str | None
    return_code: int | None
    data: Object | None
    error: Object | None
    result: Object

    @property
    def app_instance_id(self) -> str:
        return self._app.app_instance_id

    def wait(self, timeout: float = DEFAULT_WAIT) -> Operation:
        """Poll the existing operation, preserving its ID if the result cannot be confirmed."""
        deadline = deadline_after(timeout)
        current = self
        try:
            while current.state in PENDING:
                current = self._app._operation(self.operation_id, deadline)
                if current.state in PENDING:
                    time.sleep(min(POLL_SECONDS, remaining(deadline)))
        except (OSError, ProtocolError, RequestError) as exc:
            # A rejected poll says nothing about a previously accepted write.
            raise Unconfirmed(self.app_instance_id, self.operation_id) from exc
        return current


@dataclass(frozen=True)
class Module:
    """A snapshot pinned to one MID. A reused name never redirects commands."""

    _app: App
    mid: str
    name: str
    state: str
    ready: bool
    info: Object

    def describe(self) -> Object:
        return self._app._description("module.describe", {"mid": self.mid}, ("commands",))

    def health(self) -> Object:
        """Read the latest report for this MID, including retained history."""
        report = self._app._query("module.health", {"mid": self.mid})
        if report.get("mid") != self.mid:
            raise ProtocolError("Mismatched Module health MID")
        if (not isinstance(report.get("state"), str) or type(report.get("ready")) is not bool
                or report.get("health") not in ("unknown", "healthy", "degraded", "unhealthy")
                or type(report.get("current")) is not bool
                or "reason" not in report or "changedAgoMs" not in report):
            raise ProtocolError("Invalid Module health report")
        reason = report["reason"]
        age = report["changedAgoMs"]
        if reason is not None and not isinstance(reason, str):
            raise ProtocolError("Invalid Module health reason")
        if age is not None and (not isinstance(age, str) or not re.fullmatch(r"0|[1-9][0-9]{0,19}", age)
                                or int(age) >= 2**64):
            raise ProtocolError("Invalid Module health age")
        if age is None and (report["health"] != "unknown" or reason is not None):
            raise ProtocolError("Missing Module health age")
        current = report["ready"] and age is not None
        if report["ready"] != (report["state"] == "running") or report["current"] != current:
            raise ProtocolError("Inconsistent Module health state")
        return report

    def command(self, *args: str, operation_id: str | None = None) -> Operation:
        return self._app._submit("module.command", {"mid": self.mid, "args": _args(args)}, operation_id)

    def stop(self, *, operation_id: str | None = None) -> Operation:
        return self._app._submit("module.stop", {"mid": self.mid}, operation_id)


@dataclass(frozen=True)
class Topic:
    _app: App
    name: str

    def describe(self) -> Object:
        return self._app._description("topic.describe", {"topic": self.name}, ("publishers", "subscribers"))

    def stats(self) -> Object:
        return self._app._query("topic.stats", {"topic": self.name})


class Params:
    def __init__(self, app: App):
        self._app = app

    def list(self, *, search: str | None = None) -> Iterator[Object]:
        return self._app._rows("param.list", {"search": search}, "params")

    def get(self, name: str) -> Object:
        return self._app._query("param.get", {"name": name})

    def set(self, name: str, kind: str, value: str | int | float | bool,
            *, operation_id: str | None = None) -> Operation:
        if kind in ("int64", "uint64") and type(value) is int:
            value = str(value)
        params = {"name": name, "type": kind, "value": value}
        return self._app._submit("param.set", params, operation_id)

    def save(self, *, operation_id: str | None = None) -> Operation:
        return self._app._submit("param.save", {}, operation_id)

    def status(self) -> Object:
        return self._app._query("param.status", {})


class App:
    def __init__(self, connection: Connection, discovery: Object, timeout: float):
        self._connection = connection
        self._timeout = timeout
        self.discovery = discovery
        self.name: str = discovery["name"]
        self.app_instance_id: str = discovery["appInstanceId"]
        self.methods = frozenset(discovery["methods"])
        self.param = Params(self)

    def __enter__(self) -> App:
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def close(self) -> None:
        self._connection.close()

    def _query(self, method: str, params: Object, deadline: float | None = None) -> Object:
        if method not in self.methods:
            raise ProtocolError(f"App does not advertise {method}")
        request_deadline = deadline_after(self._timeout)
        if deadline is not None:
            request_deadline = min(request_deadline, deadline)
        return self._connection.exchange(method, params, request_deadline)

    def _pages(self, method: str, filters: Object) -> Iterator[Object]:
        params = {key: value for key, value in filters.items() if value is not None}
        visited: set[str] = set()
        while True:
            page = self._query(method, params)
            if "next" not in page:
                raise ProtocolError("Missing page cursor")
            next_cursor = page["next"]
            if next_cursor is not None:
                if not isinstance(next_cursor, str) or next_cursor in visited:
                    raise ProtocolError("Invalid or repeated cursor")
                visited.add(next_cursor)
                params["cursor"] = next_cursor

            yield page
            if next_cursor is None:
                return

    def _rows(self, method: str, filters: Object, key: str) -> Iterator[Object]:
        for page in self._pages(method, filters):
            rows = page.get(key)
            if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
                raise ProtocolError(f"Expected an array of {key}")
            yield from rows

    def _description(self, method: str, filters: Object, keys: tuple[str, ...]) -> Object:
        pages = self._pages(method, filters)
        combined = next(pages)
        for key in keys:
            if not isinstance(combined.get(key), list):
                raise ProtocolError(f"Missing {key}")
        for page in pages:
            for key in keys:
                if not isinstance(page.get(key), list):
                    raise ProtocolError(f"Missing {key}")
                combined[key].extend(page[key])
        combined["next"] = None
        return combined

    def _submit(self, method: str, params: Object, operation_id: str | None) -> Operation:
        if operation_id is None:
            operation_id = str(uuid.uuid4())
        return self._operation(operation_id, None, method, params)

    def _operation(self, operation_id: str, deadline: float | None,
                   method: str = "operation.get", params: Object | None = None) -> Operation:
        if not isinstance(operation_id, str) or not operation_id:
            raise ValueError("Expected a non-empty operation ID")
        request = {"appInstanceId": self.app_instance_id, "operationId": operation_id}
        if params:
            request.update(params)
        result = self._query(method, request, deadline)
        if (result.get("operationId") != operation_id or result.get("state") not in PENDING + FINAL
                or (result.get("mid") is not None and not isinstance(result["mid"], str))
                or (result.get("returnCode") is not None and type(result["returnCode"]) is not int)
                or (result.get("data") is not None and not isinstance(result["data"], dict))):
            self.close()
            raise Unconfirmed(self.app_instance_id, operation_id) from ProtocolError("Invalid operation result")
        return Operation(self, operation_id, result["state"], result.get("mid"),
                         result.get("returnCode"), result.get("data"), result.get("error"), result)

    def operation(self, operation_id: str) -> Operation:
        return self._operation(operation_id, None)

    def info(self) -> Object:
        return self._query("app.info", {})

    def shutdown(self, *, operation_id: str | None = None) -> Operation:
        """Request normal shutdown. Only the launcher can confirm process exit."""
        return self._submit("app.shutdown", {}, operation_id)

    def types(self, *, include_system: bool = False) -> Iterator[Object]:
        return self._rows("module.types", {"includeSystem": include_system}, "types")

    def modules(self, *, mid: str | None = None, name: str | None = None,
                module_type: str | None = None, state: str | None = None,
                include_system: bool = False) -> Iterator[Module]:
        filters = {"mid": mid, "name": name, "type": module_type,
                   "state": state, "includeSystem": include_system}
        for item in self._rows("module.list", filters, "modules"):
            if (not all(isinstance(item.get(key), str) for key in ("mid", "name", "state"))
                    or type(item.get("ready")) is not bool):
                raise ProtocolError("Invalid Module identity")
            yield Module(self, item["mid"], item["name"], item["state"], item["ready"], item)

    def module(self, name: str, *, include_system: bool = False) -> Module:
        matches = list(self.modules(name=name, state="running", include_system=include_system))
        if len(matches) != 1 or matches[0].name != name:
            raise LookupError(f"Expected one running Module named {name!r}")
        return matches[0]

    def start(self, module_type: str, args: Sequence[str] = (), *,
              operation_id: str | None = None) -> Operation:
        return self._submit("module.start", {"type": module_type, "args": _args(args)}, operation_id)

    def topics(self, *, search: str | None = None, schema: str | None = None) -> Iterator[Object]:
        return self._rows("topic.list", {"search": search, "schema": schema}, "topics")

    def topic(self, name: str) -> Topic:
        return Topic(self, name)
