"""Command-line adapter. Only the Python client implements the wire protocol."""

from __future__ import annotations

import argparse
import json
import sys

from .client import App, DEFAULT_TIMEOUT, DEFAULT_WAIT, Operation, connect, discover
from .errors import ControlError, RequestError, Unconfirmed
from .protocol import Object
from .transport import deadline_after


class _Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        # Keep usage errors machine-readable. Explicit --help is still for people.
        raise ValueError(message)


def _arguments(argv: list[str] | None) -> argparse.Namespace:
    parser = _Parser(
        prog="vinc-pytools",
        description="List live Apps with 'vinc-pytools list', or select an App by name.",
        allow_abbrev=False,
    )
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT, help="timeout per request (seconds)")
    parser.add_argument("--total-timeout", type=float, help="total seconds for discovery or listing pages")
    parser.add_argument("--wait", type=float, default=DEFAULT_WAIT, help="operation wait (seconds), 0 to return immediately")
    parser.add_argument("--app-instance-id", help="require this App generation on connect")
    parser.add_argument("--operation-id", help="supply an ID for a new write on a pinned App")
    parser.add_argument("app")
    commands = parser.add_subparsers(dest="action")
    commands.add_parser("discover")
    commands.add_parser("info")
    commands.add_parser("shutdown")
    commands.add_parser("operation").add_argument("id")
    for action in ("modules", "types"):
        commands.add_parser(action).add_argument("--system", action="store_true")
    for action in ("describe", "health", "stop", "command"):
        sub = commands.add_parser(action)
        sub.add_argument("name")
        if action == "command":
            sub.add_argument("args", nargs=argparse.REMAINDER)
    start = commands.add_parser("start")
    start.add_argument("type")
    start.add_argument("args", nargs=argparse.REMAINDER)

    topics = commands.add_parser("topics")
    match_name = topics.add_mutually_exclusive_group()
    match_name.add_argument("--search", help="case-sensitive substring anywhere in the Topic name")
    match_name.add_argument("--prefix", help="case-sensitive start of the full Topic name")
    topics.add_argument("--schema")
    for action in ("topic", "stats"):
        commands.add_parser(action).add_argument("name")

    param = commands.add_parser("param").add_subparsers(dest="mode", required=True)
    param.add_parser("list").add_argument("--search")
    param.add_parser("get").add_argument("name")
    update = param.add_parser("set")
    update.add_argument("name")
    update.add_argument("type")
    update.add_argument("value")
    param.add_parser("save")
    param.add_parser("status")

    options = parser.parse_args(argv)
    if options.action is None and options.app != "list":
        parser.error("missing action")
    if options.action == "topics" and options.prefix == "":
        parser.error("--prefix requires a non-empty Topic prefix")
    if options.total_timeout is not None:
        deadline_after(options.total_timeout)
        if (options.action not in (None, "types", "modules", "topics", "topic")
                and not (options.action == "param" and options.mode == "list")):
            parser.error("--total-timeout applies to list, types, modules, topics, topic and param list")
    if options.action == "operation" or options.operation_id is not None:
        if not options.app_instance_id:
            parser.error("supply --app-instance-id to identify the original App")
    if options.operation_id is not None:
        is_write = (options.action in ("command", "start", "stop", "shutdown")
                    or (options.action == "param" and options.mode in ("set", "save")))
        if not is_write:
            parser.error("--operation-id applies only to new operations")
    return options


def _param(app: App, args: argparse.Namespace):
    if args.mode == "list":
        return list(app.param.list(search=args.search, total_timeout=args.total_timeout))
    if args.mode == "get":
        return app.param.get(args.name)
    if args.mode == "save":
        return app.param.save(operation_id=args.operation_id)
    if args.mode == "status":
        return app.param.status()

    value = args.value
    if args.type == "bool":
        if value not in ("true", "false"):
            raise ValueError("Expected true or false")
        value = value == "true"
    elif args.type in ("float", "double"):
        if value not in ("nan", "inf", "-inf"):
            value = float(value)
    elif args.type != "string":
        value = int(value, 10)
    return app.param.set(args.name, args.type, value, operation_id=args.operation_id)


def _run(app: App, args: argparse.Namespace):
    match args.action:
        case "discover":
            return app.discovery
        case "info":
            return app.info()
        case "shutdown":
            return app.shutdown(operation_id=args.operation_id)
        case "operation":
            return app.operation(args.id)
        case "modules":
            return [m.info for m in app.modules(include_system=args.system, total_timeout=args.total_timeout)]
        case "types":
            return list(app.types(include_system=args.system, total_timeout=args.total_timeout))
        case "describe":
            return app.module(args.name).describe()
        case "health":
            return app.module(args.name, include_system=True).health()
        case "command":
            return app.module(args.name).command(*args.args, operation_id=args.operation_id)
        case "start":
            return app.start(args.type, args.args, operation_id=args.operation_id)
        case "stop":
            return app.module(args.name).stop(operation_id=args.operation_id)
        case "topics":
            return list(app.topics(search=args.search, prefix=args.prefix, schema=args.schema,
                                   total_timeout=args.total_timeout))
        case "topic":
            return app.topic(args.name).describe(total_timeout=args.total_timeout)
        case "stats":
            return app.topic(args.name).stats()
        case "param":
            return _param(app, args)
    raise ValueError("Unsupported action")


def _error(obj: Object, status: int = 2) -> int:
    print(json.dumps({"error": obj}), file=sys.stderr)
    return status


def main(argv: list[str] | None = None) -> int:
    try:
        args = _arguments(argv)
        if args.wait != 0:
            deadline_after(args.wait)
        if args.action is None:
            print(json.dumps(list(discover(timeout=args.timeout, total_timeout=args.total_timeout))))
            return 0

        with connect(args.app, timeout=args.timeout, app_instance_id=args.app_instance_id) as app:
            result = _run(app, args)
            if isinstance(result, Operation):
                if args.wait and args.action != "shutdown":
                    result = result.wait(args.wait)
                print(json.dumps({**result.result, "appInstanceId": result.app_instance_id}))
                if result.state == "outcome_unknown":
                    return 3
                if result.state == "failed":
                    return 1
            else:
                print(json.dumps(result))
        return 0
    except RequestError as exc:
        return _error(exc.error)
    except Unconfirmed as exc:
        report: Object = {"reason": exc.reason, "operationId": exc.operation_id,
                          "appInstanceId": exc.app_instance_id, "message": str(exc)}
        if isinstance(exc.__cause__, RequestError):
            report["requestError"] = exc.__cause__.error
        if isinstance(exc.__cause__, ControlError):
            report["cause"] = exc.__cause__.reason
        elif isinstance(exc.__cause__, OSError):
            report["cause"] = "timeout" if isinstance(exc.__cause__, TimeoutError) else "connection_lost"
        return _error(report, 3)
    except ControlError as exc:
        return _error({"reason": exc.reason, "message": str(exc)})
    except LookupError as exc:
        return _error({"reason": "module_not_found", "message": str(exc)})
    except ValueError as exc:
        return _error({"reason": "invalid_params", "message": str(exc)})
