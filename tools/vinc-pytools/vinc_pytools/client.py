"""Connect to a running Open-VINC App without using its Shell or Python runtime."""

from __future__ import annotations

from collections.abc import Iterator, Sequence
from dataclasses import dataclass
import os
from pathlib import Path
import re
import stat
import tempfile
import time
import uuid

from .errors import ControlError, ProtocolError, RequestError, Unconfirmed
from .protocol import Connection, Object, decode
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
        raise ControlError("Control discovery requires an absolute HOME", reason="discovery_failed")
    return home / ".open-vinc-state" / "control"


def _announcement(name: str) -> Object:
    if not APP_NAME.fullmatch(name):
        raise ValueError("Invalid App name")
    path = _directory() / f"app-{name}.json"
    if not stat.S_ISREG(path.lstat().st_mode):
        raise FileNotFoundError(f"No Control announcement for {name}")
    with path.open("rb") as source:
        data = source.read(MAX_ANNOUNCEMENT + 1)
    if len(data) > MAX_ANNOUNCEMENT:
        raise ProtocolError("Control announcement too long")

    record = decode(data)
    for key in ("appInstanceId", "apiVersion", "endpoint", "pid"):
        if not isinstance(record.get(key), str) or not record[key]:
            raise ProtocolError(f"Invalid Control announcement field {key}")
    if record.get("name") != name or record.get("transport") != "local":
        raise ProtocolError("Mismatched Control announcement")
    if not API_VERSION.fullmatch(record["apiVersion"]):
        raise ProtocolError("Unsupported Control API version", reason="protocol_mismatch")
    return record


def connect(name: str, *, app_instance_id: str | None = None, timeout: float = DEFAULT_TIMEOUT) -> App:
    """Connect once. Pass the recorded App ID when following up an earlier operation."""
    deadline = deadline_after(timeout)
    try:
        record = _announcement(name)
    except FileNotFoundError as exc:
        raise ControlError(f"No Control announcement for {name}", reason="app_unavailable") from exc
    except OSError as exc:
        raise ControlError("Cannot read Control announcement", reason="discovery_failed") from exc

    if app_instance_id is not None and app_instance_id != record["appInstanceId"]:
        raise ProtocolError("App generation changed", reason="app_instance_changed")
    return _connect(record, timeout, deadline)


def _connect(record: Object, timeout: float, deadline: float) -> App:
    remaining(deadline)
    try:
        connection = Connection(open_stream(record["endpoint"], deadline))
    except TimeoutError as exc:
        raise ControlError("Control connection timed out", reason="timeout") from exc
    except (FileNotFoundError, ConnectionError) as exc:
        raise ControlError("Control endpoint is unavailable", reason="app_unavailable") from exc
    except OSError as exc:
        raise ControlError("Cannot open local Control transport", reason="transport_unavailable") from exc
    except ValueError as exc:
        raise ProtocolError("Invalid Control endpoint") from exc

    try:
        info = connection.exchange("control.discover", {}, deadline)
        if not isinstance(info.get("appInstanceId"), str) or not info["appInstanceId"]:
            raise ProtocolError("Missing App generation in Control handshake")
        if info["appInstanceId"] != record["appInstanceId"]:
            raise ProtocolError("App generation changed during handshake", reason="app_instance_changed")
        if any(info.get(key) != record[key] for key in ("name", "apiVersion")):
            raise ProtocolError("Control listener does not match announcement", reason="protocol_mismatch")
        methods = info.get("methods")
        if (not isinstance(methods, list) or "control.discover" not in methods
                or not all(isinstance(method, str) for method in methods)):
            raise ProtocolError("Invalid Control method list")
        return App(connection, info, timeout)
    except BaseException:
        connection.close()
        raise


def discover(*, timeout: float = DEFAULT_TIMEOUT, total_timeout: float | None = None) -> Iterator[Object]:
    """Skip stale announcements. A transport failure or timeout leaves discovery incomplete."""
    deadline_after(timeout)
    deadline = deadline_after(total_timeout) if total_timeout is not None else None
    # glob() can hide a failure to read the directory. Only an absent directory is empty.
    try:
        entries = sorted(path for path in _directory().iterdir() if path.match("app-*.json"))
    except FileNotFoundError:
        return
    except OSError as exc:
        raise ControlError("Cannot enumerate Control announcements", reason="discovery_failed") from exc

    if deadline is not None:
        remaining(deadline)
    for path in entries:
        attempt = deadline_after(timeout)
        if deadline is not None:
            remaining(deadline)
            attempt = min(attempt, deadline)
        name = path.stem.removeprefix("app-")
        if not APP_NAME.fullmatch(name):
            continue
        # Malformed leftover files are not live endpoints. Once connected, report
        # handshake and transport errors rather than returning a misleading empty list.
        try:
            record = _announcement(name)
        except FileNotFoundError:
            continue
        except ProtocolError as exc:
            if exc.reason == "invalid_response":
                continue
            raise
        except OSError as exc:
            raise ControlError("Cannot read Control announcement", reason="discovery_failed") from exc

        try:
            with _connect(record, timeout, attempt) as app:
                info = app.discovery
        except ControlError as exc:
            if exc.reason == "app_unavailable" and not isinstance(exc, RequestError):
                continue
            raise
        if deadline is not None:
            remaining(deadline)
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
                current = self._app._operation(self.operation_id, deadline, previous=current)
                if current.state in PENDING:
                    time.sleep(min(POLL_SECONDS, remaining(deadline)))
        except Unconfirmed:
            raise
        except ControlError as exc:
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

    def describe_page(self, *, cursor: str | None = None) -> Object:
        return self._app.module_describe_page(self.mid, cursor=cursor)

    def describe(self, *, total_timeout: float | None = None) -> Object:
        return self._app._description("module.describe", {"mid": self.mid}, total_timeout)

    def health(self) -> Object:
        """Read the latest report for this MID, including retained history."""
        return self._app.module_health(self.mid)

    def command(self, *args: str, operation_id: str | None = None) -> Operation:
        return self._app._submit("module.command", {"mid": self.mid, "args": _args(args)}, operation_id)

    def stop(self, *, operation_id: str | None = None) -> Operation:
        return self._app._submit("module.stop", {"mid": self.mid}, operation_id)


@dataclass(frozen=True)
class Topic:
    _app: App
    name: str

    def describe_page(self, *, cursor: str | None = None) -> Object:
        return self._app._page("topic.describe", {"topic": self.name}, cursor)

    def describe(self, *, total_timeout: float | None = None) -> Object:
        return self._app._description("topic.describe", {"topic": self.name}, total_timeout)

    def stats(self) -> Object:
        return self._app._query("topic.stats", {"topic": self.name})


class Params:
    def __init__(self, app: App):
        self._app = app

    def list_page(self, *, search: str | None = None, cursor: str | None = None) -> Object:
        return self._app._page("param.list", {"search": search}, cursor)

    def list(self, *, search: str | None = None, total_timeout: float | None = None) -> Iterator[Object]:
        return self._app._rows("param.list", {"search": search}, total_timeout)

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
            raise ProtocolError(f"App does not advertise {method}", reason="unsupported_method")
        request_deadline = deadline_after(self._timeout)
        if deadline is not None:
            request_deadline = min(request_deadline, deadline)
        return self._connection.exchange(method, params, request_deadline)

    _PAGE_ARRAYS = {
        "module.types": ("types",),
        "module.list": ("modules",),
        "module.describe": ("commands",),
        "topic.list": ("topics",),
        "topic.describe": ("publishers", "subscribers"),
        "param.list": ("params",),
    }

    @staticmethod
    def _valid_mid(mid: object) -> bool:
        # The largest signed 64-bit value belongs to the central process.
        return (isinstance(mid, str) and re.fullmatch(r"[1-9][0-9]{0,18}", mid) is not None
                and int(mid) <= 2**63 - 2)

    @classmethod
    def _validate_modules(cls, modules: list[Object], filters: Object) -> None:
        previous = 0
        for item in modules:
            mid = item.get("mid")
            if (not cls._valid_mid(mid) or int(mid) <= previous
                    or not isinstance(item.get("name"), str) or not isinstance(item.get("state"), str)
                    or type(item.get("ready")) is not bool):
                raise ProtocolError("Invalid Module identity")
            if any(key in filters and item.get(key) != filters[key] for key in ("mid", "name", "type", "state")):
                raise ProtocolError("Module does not match requested filters")
            previous = int(mid)

    def _page(self, method: str, filters: Object, cursor: str | None, deadline: float | None = None) -> Object:
        # Persist the exact filter shape, including explicit False, on every continuation.
        params = {key: value for key, value in filters.items() if value is not None}
        if (method == "module.describe" or "mid" in params) and not self._valid_mid(params.get("mid")):
            raise ValueError("Expected a canonical decimal Module ID")
        if cursor is not None:
            if not isinstance(cursor, str) or not cursor:
                raise ValueError("Expected a non-empty page cursor")
            params["cursor"] = cursor

        page = self._query(method, params, deadline)
        if "next" not in page:
            raise ProtocolError("Missing page cursor")
        token = page["next"]
        if token is not None and (not isinstance(token, str) or not token or token == cursor):
            raise ProtocolError("Invalid or repeated cursor")

        for key in self._PAGE_ARRAYS[method]:
            rows = page.get(key)
            if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
                raise ProtocolError(f"Expected an array of {key}")

        if method == "module.list":
            self._validate_modules(page["modules"], params)
        elif method == "topic.list" and "prefix" in params:
            for item in page["topics"]:
                name = item.get("name")
                if not isinstance(name, str) or not name.startswith(params["prefix"]):
                    raise ProtocolError("Topic does not match the requested prefix")
        elif method == "module.describe":
            if (page.get("mid") != params["mid"] or type(page.get("acceptsCommandArgs")) is not bool
                    or type(page.get("commandDescriptionsComplete")) is not bool):
                raise ProtocolError("Invalid Module description")
        elif method == "topic.describe":
            schema = page.get("schema")
            if (page.get("topic") != params["topic"] or page.get("kind") not in ("local", "remote", "dedicated")
                    or not isinstance(schema, str) or not re.fullmatch(r"0|[1-9][0-9]{0,19}", schema)
                    or int(schema) >= 2**64):
                raise ProtocolError("Invalid Topic description")
        return page

    def _pages(self, method: str, filters: Object, total_timeout: float | None) -> Iterator[Object]:
        # Start once on first iteration. Pauses between pages consume the same budget.
        deadline = deadline_after(total_timeout) if total_timeout is not None else None
        cursor = None
        visited: set[str] = set()
        last_mid = 0
        while True:
            page = self._page(method, filters, cursor, deadline)
            if deadline is not None:
                remaining(deadline)
            cursor = page["next"]
            if cursor is not None:
                if cursor in visited:
                    raise ProtocolError("Repeated page cursor")
                visited.add(cursor)
            if method == "module.list" and page["modules"]:
                if int(page["modules"][0]["mid"]) <= last_mid:
                    raise ProtocolError("Module pages are not ordered by MID")
                last_mid = int(page["modules"][-1]["mid"])

            yield page
            if cursor is None:
                return

    def _rows(self, method: str, filters: Object, total_timeout: float | None) -> Iterator[Object]:
        (key,) = self._PAGE_ARRAYS[method]
        for page in self._pages(method, filters, total_timeout):
            yield from page[key]

    def _description(self, method: str, filters: Object, total_timeout: float | None) -> Object:
        pages = self._pages(method, filters, total_timeout)
        combined = next(pages)
        # A stopped Module or a recreated Topic can invalidate a previously read page.
        if method == "module.describe":
            metadata = ("acceptsCommandArgs", "commandDescriptionsComplete")
        else:
            metadata = ("kind", "schema")
        for page in pages:
            if any(page[key] != combined[key] for key in metadata):
                raise ProtocolError("Description changed between pages")
            for key in self._PAGE_ARRAYS[method]:
                combined[key].extend(page[key])
        combined["next"] = None
        return combined

    def _submit(self, method: str, params: Object, operation_id: str | None) -> Operation:
        if operation_id is None:
            operation_id = str(uuid.uuid4())
        return self._operation(operation_id, None, method, params)

    def _operation(self, operation_id: str, deadline: float | None,
                   method: str = "operation.get", params: Object | None = None, *,
                   previous: Operation | None = None) -> Operation:
        if not isinstance(operation_id, str) or not operation_id:
            raise ValueError("Expected a non-empty operation ID")
        request = {"appInstanceId": self.app_instance_id, "operationId": operation_id}
        if params:
            request.update(params)
        result = self._query(method, request, deadline)
        expected_mid = previous.mid if previous else request.get("mid")
        expected_method = previous.result.get("method") if previous else method
        method_mismatch = (expected_method not in (None, "operation.get")
                           and result.get("method", expected_method) != expected_method)
        if (method_mismatch or result.get("operationId") != operation_id or result.get("state") not in PENDING + FINAL
                or (result.get("mid") is not None and not self._valid_mid(result["mid"]))
                or (expected_mid is not None and result.get("mid") != expected_mid)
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

    def types_page(self, *, include_system: bool = False, cursor: str | None = None) -> Object:
        return self._page("module.types", {"includeSystem": include_system}, cursor)

    def types(self, *, include_system: bool = False, total_timeout: float | None = None) -> Iterator[Object]:
        return self._rows("module.types", {"includeSystem": include_system}, total_timeout)

    @staticmethod
    def _module_filters(mid: str | None, name: str | None, module_type: str | None,
                        state: str | None, include_system: bool) -> Object:
        return {"mid": mid, "name": name, "type": module_type, "state": state, "includeSystem": include_system}

    def modules_page(self, *, mid: str | None = None, name: str | None = None,
                     module_type: str | None = None, state: str | None = None,
                     include_system: bool = False, cursor: str | None = None) -> Object:
        """Return one wire page of Module dictionaries, including its opaque next cursor."""
        filters = self._module_filters(mid, name, module_type, state, include_system)
        return self._page("module.list", filters, cursor)

    def modules(self, *, mid: str | None = None, name: str | None = None,
                module_type: str | None = None, state: str | None = None,
                include_system: bool = False, total_timeout: float | None = None) -> Iterator[Module]:
        filters = self._module_filters(mid, name, module_type, state, include_system)
        for item in self._rows("module.list", filters, total_timeout):
            yield Module(self, item["mid"], item["name"], item["state"], item["ready"], item)

    def module(self, name: str, *, include_system: bool = False, total_timeout: float | None = None) -> Module:
        matches = list(self.modules(name=name, state="running", include_system=include_system,
                                    total_timeout=total_timeout))
        if len(matches) != 1 or matches[0].name != name:
            raise LookupError(f"Expected one running Module named {name!r}")
        return matches[0]

    def module_describe_page(self, mid: str, *, cursor: str | None = None) -> Object:
        """Read one page for the exact MID without resolving a Module by name."""
        return self._page("module.describe", {"mid": mid}, cursor)

    def module_health(self, mid: str) -> Object:
        """Read one current or retained MID without a preceding Module list request."""
        if not self._valid_mid(mid):
            raise ValueError("Expected a canonical decimal Module ID")
        report = self._query("module.health", {"mid": mid})
        if report.get("mid") != mid:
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

    def start(self, module_type: str, args: Sequence[str] = (), *,
              operation_id: str | None = None) -> Operation:
        return self._submit("module.start", {"type": module_type, "args": _args(args)}, operation_id)

    @property
    def supports_topic_prefix(self) -> bool:
        """Whether this App advertised prefix lookup in control.discover."""
        features = self.discovery.get("features")
        return isinstance(features, dict) and features.get("topicPrefix") is True

    def _topic_filters(self, search: str | None, prefix: str | None, schema: str | None) -> Object:
        if prefix is not None:
            if search is not None:
                raise ValueError("Choose either search or prefix")
            if not isinstance(prefix, str) or not prefix or "\0" in prefix:
                raise ValueError("Expected a non-empty Topic prefix without NUL")
            if not self.supports_topic_prefix:
                raise ProtocolError("App does not advertise topicPrefix", reason="unsupported_feature")
        return {"search": search, "prefix": prefix, "schema": schema}

    def topics_page(self, *, search: str | None = None, prefix: str | None = None,
                    schema: str | None = None, cursor: str | None = None) -> Object:
        """Request one page by substring or exact leading text, with an optional schema."""
        filters = self._topic_filters(search, prefix, schema)
        return self._page("topic.list", filters, cursor)

    def topics(self, *, search: str | None = None, prefix: str | None = None,
               schema: str | None = None, total_timeout: float | None = None) -> Iterator[Object]:
        """Iterate matching Topics, following cursors even across empty pages."""
        filters = self._topic_filters(search, prefix, schema)
        return self._rows("topic.list", filters, total_timeout)

    def topic(self, name: str) -> Topic:
        return Topic(self, name)
