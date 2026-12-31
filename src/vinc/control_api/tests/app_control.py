"""Exercise all 19 Control methods on a relocated standard example App."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import json
from pathlib import Path
import shutil
import threading

from control_fixture import check, deployment, running, STOP_SECONDS, use_client, wait_for

TOPIC = "control/frames"
MODULE = "controlDemo"
TYPE = "userExampleModule"
ARGS = ["--name", MODULE, "--topic", TOPIC]
METHODS = {
    "control.discover", "app.info", "app.shutdown", "operation.get", "module.command", "module.list",
    "module.health", "module.describe", "module.stop", "module.start", "module.types", "topic.list", "topic.describe",
    "topic.stats", "param.list", "param.get", "param.set", "param.save", "param.status",
}


def live_app(name, child):
    from vinc_pytools import ControlError, connect

    def try_connect():
        try:
            return connect(name)
        except ControlError as exc:
            if exc.reason != "app_unavailable":
                raise
            return None

    app = wait_for(try_connect, child, "Control listener")
    try:
        wait_for(lambda: app.info()["state"] == "running", child, "running central")
        check(app.info()["pid"] == str(child.pid), "connected to another App")
        check(app.discovery["apiVersion"] == "1.1" and METHODS <= app.methods, app.discovery)
        return app
    except BaseException:
        app.close()
        raise


def expect_error(action, *reasons):
    from vinc_pytools import RequestError

    try:
        action()
    except RequestError as exc:
        check(exc.reason in reasons, exc.error)
        return
    raise AssertionError(f"Expected {reasons}")


def success(operation):
    result = operation.wait()
    check(result.state == "succeeded", result.result)
    return result


def check_stream(name, instance_id):
    from vinc_pytools.client import _announcement
    from vinc_pytools.protocol import MAX_REPLY, MAX_REQUEST, decode
    from vinc_pytools.transport import deadline_after, open_stream

    endpoint = _announcement(name)["endpoint"]
    deadline = deadline_after(10)
    with closing(open_stream(endpoint, deadline)) as stream:
        pending = bytearray()

        def receive():
            while b"\n" not in pending:
                part = stream.recv(4096, deadline)
                check(part and len(pending) <= MAX_REPLY, "truncated or oversized raw reply")
                pending.extend(part)
            end = pending.index(b"\n")
            line = decode(pending[:end])
            del pending[:end + 1]
            return line

        for byte in b'{"jsonrpc":"2.0","method":"control.discover","id":"hello"}\n':
            stream.sendall(bytes([byte]), deadline)
        hello = receive()
        check(hello["id"] == "hello" and hello["result"]["appInstanceId"] == instance_id, hello)

        # A syntactically valid notification must have neither reply nor effect.
        shutdown = {"jsonrpc": "2.0", "method": "app.shutdown",
                    "params": {"appInstanceId": instance_id, "operationId": "ignored"}}
        stream.sendall(json.dumps(shutdown).encode("utf-8") + b"\n"
                       b'{"jsonrpc":"2.0","id":1,"method":"module.list"}\n'
                       b'{"jsonrpc":"2.0","id":2,"method":"app.info"}\n'
                       b'{"jsonrpc":"2.0","id":"x","method":"not.real"}\n'
                       b'{"jsonrpc":"2.0","id":3,"method":"app.info","params":{"extra":0}}\n', deadline)
        results = {}
        for _ in range(4):
            response = receive()
            results[response["id"]] = response
        check("modules" in results[1]["result"] and results[2]["result"]["state"] == "running", results)
        check(results["x"]["error"]["code"] == -32601 and results[3]["error"]["code"] == -32602, results)

        for bad in (b"{", b"[]", b'{"jsonrpc":"2.0","id":1,"id":2,"method":"app.shutdown"}', b'"\xff"'):
            stream.sendall(bad + b"\n", deadline)
            error = receive()
            check(error["error"]["code"] in (-32600, -32700), error)

        stream.sendall(b"x" * (MAX_REQUEST + 1), deadline)
        try:
            check(stream.recv(1, deadline) == b"", "oversized line was accepted")
        except ConnectionError:
            pass


def check_commands(app, child):
    from vinc_pytools import connect

    available = list(app.types())
    check(any(item["name"] == TYPE and item["startable"] for item in available), available)
    check(all(item["kind"] != "system" for item in available), available)
    check(any(item["name"] == "vincControl" and not item["startable"]
              for item in app.types(include_system=True)), "missing system catalog")
    expect_error(lambda: app.start("vincControl"), "system_module_protected")
    expect_error(lambda: app.start("noSuchType"), "module_type_not_found")
    system = wait_for(lambda: next(app.modules(name="control", include_system=True, state="running"), None),
                      child, "running Control")
    expect_error(system.stop, "system_module_protected")
    expect_error(lambda: system.command("status"), "system_module_protected")
    check(system.health()["mid"] == system.mid, "System Module health unavailable")
    check(app.module_health(system.mid)["mid"] == system.mid, "wrong System Module health MID")
    expect_error(lambda: app.operation("ignored"), "operation_unknown")
    for params in ({}, {"mid": 7}, {"mid": "0"}, {"mid": "07"}, {"mid": str(2**63 - 1)},
                   {"mid": system.mid, "cursor": "other"}, {"mid": system.mid, "operationId": "ignored"}):
        expect_error(lambda: app._query("module.health", params), "invalid_params")
    expect_error(lambda: app._query("module.health", {"mid": str(2**63 - 2)}), "module_not_found")

    first = success(app.start(TYPE, ARGS))
    module = app.module(MODULE)
    check(module.ready and module.mid == first.mid, module.info)
    check(module.info["health"] == "healthy" and "reason" not in module.info
          and "changedAgoMs" not in module.info and "current" not in module.info, module.info)
    waiting = module.health()
    check(waiting["current"] and waiting["ready"] and waiting["health"] == "healthy"
          and waiting["reason"] == "waiting_for_source" and waiting["changedAgoMs"] is not None, waiting)
    duplicate = app.start(TYPE, ARGS).wait()
    check(duplicate.state == "failed" and duplicate.error["data"]["reason"] == "module_name_exists",
          duplicate.result)
    check(app.module(MODULE).mid == first.mid, "name conflict replaced live Module")
    catalog = module.describe()
    check(app.module_describe_page(module.mid) == module.describe_page(), "different catalog for same MID")
    check(catalog["acceptsCommandArgs"] and not catalog["commandDescriptionsComplete"], catalog)
    paths = [row["path"] for row in catalog["commands"]]
    check(["status"] in paths and ["push"] in paths, paths)
    status = success(module.command("status"))
    check(status.return_code == 0 and status.data["stream"]["topic"] == TOPIC, status.result)
    rejected = module.command("invalid", MODULE, "", "參數 一", '"').wait()
    check(rejected.state == "failed" and rejected.return_code == 1 and rejected.error is None, rejected.result)

    topic = app.topic(TOPIC)
    page = list(app.topics(search=TOPIC))
    check(len(page) == 1 and page[0]["publisherCount"] == 1, page)
    check(app.topics_page(search=TOPIC)["topics"] == page, "Topic search disagrees with full scan")
    check(app.supports_topic_prefix, "missing Topic range capability")
    check(list(app.topics(prefix="control/", schema=page[0]["schema"])) == page, "prefix with schema")
    check(list(app.topics(search=TOPIC, schema="0")) == page, "zero means no schema filter")
    check(list(app.topics(prefix=TOPIC, schema="0")) == page, "prefix changed zero schema handling")
    check(app.topics_page(prefix=TOPIC) == {"topics": page, "next": None}, "inclusive first key")
    check(list(app.topics(search="frames")) == page, "substring changed")
    check(app.topics_page(prefix="frames") == {"topics": [], "next": None}, "prefix matched a suffix")
    for filters in ({"prefix": ""}, {"prefix": "control/", "search": ""}, {"prefix": 1},
                    {"prefix": "a\0b"}, {"prefix": "control/", "schema": "00"}):
        expect_error(lambda: app._query("topic.list", filters), "invalid_params")
    details = topic.describe()
    check(topic.describe_page() == details, "unexpected endpoint page")
    check(details["publishers"][0]["mid"] == first.mid and len(details["subscribers"]) == 2, details)
    check(details["publishers"][0]["allocation"] == "eager", details)
    before = int(topic.stats()["publishers"][0]["published"])
    check(before == 0, "health inspection caused publication")
    expect_error(lambda: app.topic("absent").stats(), "topic_not_found")

    # A simultaneous duplicate must have exactly one observable side effect.
    barrier = threading.Barrier(2, timeout=10)
    operation_id = "publish-one"

    def publish(target):
        barrier.wait()
        return target.command("push", "123", operation_id=operation_id)

    with connect(app.name, app_instance_id=app.app_instance_id) as second:
        other = second.module(MODULE)
        with ThreadPoolExecutor(max_workers=2) as pool:
            accepted = list(pool.map(publish, (module, other)))
        check(all(op.operation_id == operation_id for op in accepted), accepted)
    with connect(app.name, app_instance_id=app.app_instance_id) as reconnected:
        success(reconnected.operation(operation_id))
    expect_error(lambda: module.command("push", "456", operation_id=operation_id), "operation_conflict")
    stats = topic.stats()
    check(int(stats["publishers"][0]["published"]) == before + 1, stats)
    check(int(stats["readerTotals"]["lostMessages"]) == 0, stats)
    wait_for(lambda: module.health()["reason"] == "source_received", child, "first source callback")
    report = module.health()
    check(report["current"] and report["health"] == "healthy", report)
    check(success(module.command("last")).return_code == 0, "unlisted command failed")

    gain = f"{MODULE}.gain"
    check(any(row["name"] == gain for row in app.param.list_page(search=gain)["params"]), "missing gain page")
    check(any(row["name"] == gain for row in app.param.list(search=MODULE)), "missing gain")
    check(app.param.get(gain)["type"] == "double", "incorrect gain type")
    success(app.param.set(gain, "double", 2.5))
    check(app.param.get(gain)["value"] == 2.5, "gain not committed")
    check(app.param.status()["persistenceEnabled"], "missing parameter persistence")
    stopped = success(module.stop()).result
    check(stopped["exit"]["mid"] == first.mid and stopped["exit"]["kind"] == "code", stopped)
    check(stopped["failure"] is None and stopped["cleanupFailure"] is None, stopped)
    check(not stopped["terminationRequested"], stopped)
    second = success(app.start(TYPE, ARGS))
    check(second.mid != first.mid, "MID reused")
    history = module.health()
    check(app.module_health(first.mid)["state"] == "stopped", "MID lookup followed name reuse")
    check(app.module_health(second.mid)["state"] == "running", "new MID is not running")
    check(history["state"] == "stopped" and not history["ready"] and not history["current"]
          and history["reason"] == "source_received" and history["changedAgoMs"] is not None, history)
    check(app.module(MODULE).health()["reason"] == "waiting_for_source", "replacement inherited source state")
    check(success(module.command("push", "123", operation_id=operation_id)).mid == first.mid,
          "duplicate lost its original target")
    expect_error(lambda: module.command("push", "9"), "module_not_found", "not_ready")
    check(int(topic.stats()["publishers"][0]["published"]) == 0, "old MID changed replacement")
    success(app.module(MODULE).stop())


def check_python_module(app):
    # The standard Python base class requires an explicit instance name.
    # Verify a rejected name does not poison a subsequent valid start.
    invalid = app.start("framework").wait()
    check(invalid.state == "failed" and invalid.error["data"]["reason"] == "operation_failed",
          invalid.result)
    started = success(app.start("framework", ["--name", "sampleProbe", "health"]))
    module = next(app.modules(mid=started.mid))
    report = module.health()
    check(report["health"] == "healthy" and report["reason"] == "等待來源", report)
    for command, level, reason in (("degrade", "degraded", "slow_source"),
                                   ("fail-source", "unhealthy", "source_failed"),
                                   ("withdraw", "unknown", None),
                                   ("recover", "healthy", None)):
        success(module.command(command))
        report = module.health()
        check(report["health"] == level and report["reason"] == reason and report["ready"]
              and report["current"] and report["changedAgoMs"] is not None, report)
        check(next(app.modules(mid=started.mid)).info["health"] == level, report)
    commands = module.describe()["commands"]
    check(any(row["path"] == ["sensor", "status"] for row in commands), commands)
    exposure = next(row for row in commands if row["path"] == ["exposure"])
    check(exposure["arguments"][0]["maximum"] == 500, exposure)
    status = success(module.command("sensor", "status"))
    check(status.data["samples"] == [None, False, -1, 0.5, {"last": str(2**64 - 1)}], status.data)
    explicit = module.command("explicit").wait()
    check(explicit.state == "failed" and explicit.return_code == -9 and explicit.data == {"reason": "busy"},
          explicit.result)
    check(success(module.command("empty")).data == {}, "empty data confused with absent data")
    check(module.command("cyclic").wait().state == "outcome_unknown", "non-encodable result")
    check(success(module.command("sensor", "status")).data == status.data, "recovery after cycle")
    stopped = success(module.stop()).result
    check(stopped["exit"]["mid"] == started.mid, stopped)
    history = module.health()
    check(history["health"] == "healthy" and not history["current"] and not history["ready"], history)


def shutdown(app, child):
    from vinc_pytools import Unconfirmed

    try:
        result = app.shutdown()
        check(result.state in ("accepted", "running", "succeeded"), result.result)
    except Unconfirmed:
        # The ACK is best effort. Only an actual clean process exit counts.
        pass
    check(child.wait(timeout=STOP_SECONDS) == 0, "App failed to exit normally")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--name", default="open-vinc")
    parser.add_argument("--installed", action="store_true")
    parser.add_argument("--transport", type=Path)
    parser.add_argument("--module-python", type=Path, help="also test a Python-enabled App with this interpreter")
    options = parser.parse_args()
    use_client(options)
    from control_capacity import check_capacity
    from vinc_pytools import ControlError, connect, discover
    from vinc_pytools.client import _directory

    name = options.name
    with deployment(options.app, name) as binary:
        extra = []
        if options.module_python:
            target = binary.parent / "extensions/python/framework"
            target.mkdir(parents=True)
            fixture = Path(__file__).resolve().parents[2] / "module_system/python/tests/fixtures/framework/framework.py"
            shutil.copy2(fixture, target)
            extra = ["--python", str(options.module_python.absolute())]
        with running(binary, "--control", *extra) as child, live_app(name, child) as app:
            generation = app.app_instance_id
            check(app.info()["startupScript"]["state"] == "none", "unexpected script state")
            check_capacity(app)
            check([row["appInstanceId"] for row in discover(total_timeout=5)] == [generation], "incorrect discovery")
            check_stream(name, generation)
            check_commands(app, child)
            if options.module_python:
                check_python_module(app)
            enabled = "vinc.control_enabled"
            check(app.param.get(enabled)["value"] is False, "--control changed the persistent default")
            success(app.param.set(enabled, "bool", True))
            success(app.param.save())
            shutdown(app, child)
        check(not (_directory() / f"app-{name}.json").exists(), "stale announcement")

        with running(binary, *extra) as child, live_app(name, child) as app:
            check(app.app_instance_id != generation, "central reused App identity")
            try:
                with connect(name, app_instance_id=generation):
                    raise AssertionError("Client connected to a replacement App")
            except ControlError as exc:
                check(exc.reason == "app_instance_changed", exc)
            check(app.param.get(enabled)["value"] is True, "control setting not restored")
            expect_error(lambda: app._query("app.shutdown", {
                "operationId": "stale", "appInstanceId": generation}), "app_instance_changed")
            check(app.info()["state"] == "running", "stale request shut down a different generation")
            # Obstruct only the temporary file in this test's private copy.
            # A failed save must preserve both the old file and the new live value.
            saved = binary.parent / "vinc_data" / name / "params.toml"
            original = saved.read_bytes()
            success(app.param.set(enabled, "bool", False))
            saved.with_suffix(".toml.tmp").mkdir()
            failed = app.param.save().wait()
            check(failed.state == "failed" and failed.error is not None, failed.result)
            check(app.param.status()["lastError"] is not None, "missing persistence failure")
            check(app.param.get(enabled)["value"] is False, "failed save rolled back a live edit")
            check(saved.read_bytes() == original, "failed save modified the persisted file")
            shutdown(app, child)
    print("Control API 1.1: 19 methods, two App generations, Module health and one publish verified")


if __name__ == "__main__":
    main()
