"""Exercise Control in isolation, with a byte stream that records every write."""

from collections import deque
from contextlib import redirect_stdout, redirect_stderr
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

if "--installed" in sys.argv:
    sys.argv.remove("--installed")
else:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools" / "vinc-pytools"))

from vinc_pytools import ControlError, ProtocolError, RequestError, Unconfirmed, connect, discover
from vinc_pytools.cli import main
from vinc_pytools.protocol import MAX_REPLY, MAX_REQUEST, decode
from vinc_pytools.transport import deadline_after, open_stream, remaining

METHODS = [
    "control.discover", "app.info", "app.shutdown", "operation.get", "module.command", "module.list",
    "module.health", "module.describe", "module.stop", "module.start", "module.types", "topic.list", "topic.describe",
    "topic.stats", "param.list", "param.get", "param.set", "param.save", "param.status",
]
IDENTITY = {"name": "demo", "appInstanceId": "generation-a", "apiVersion": "1.1"}
HELLO = {**IDENTITY, "methods": METHODS}
CAMERA = {"name": "cam", "mid": "9", "ready": True, "state": "running"}
REPORT = {"mid": "9", "ready": True, "state": "running", "health": "healthy",
          "reason": "waiting_for_source", "changedAgoMs": "0", "current": True}


class FakeStream:
    def __init__(self):
        self.script = deque([HELLO])
        self.sent = []
        self.pending = b""
        self.closed = False
        self.chunk = 4096

    def sendall(self, data, deadline):
        remaining(deadline)
        if self.pending or self.closed or not data.endswith(b"\n") or data.count(b"\n") != 1:
            raise AssertionError("bad send")
        call = decode(data[:-1])
        self.sent.append(call)
        response = self.script.popleft()
        if isinstance(response, BaseException):
            raise response
        if isinstance(response, bytes):
            self.pending = response
            return
        body = {"jsonrpc": "2.0", "id": call["id"]}
        key = "error" if "code" in response else "result"
        body[key] = response
        self.pending = json.dumps(body, ensure_ascii=False).encode("utf-8") + b"\n"

    def recv(self, size, deadline):
        remaining(deadline)
        count = min(self.chunk, size)
        block = self.pending[:count]
        self.pending = self.pending[count:]
        return block

    def close(self):
        self.closed = True


class ClientTest(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        self.root = Path(directory).resolve()
        self.stream = FakeStream()
        self.open = self.enterContext(patch("vinc_pytools.client.open_stream", return_value=self.stream))
        self.enterContext(patch("vinc_pytools.client._directory", return_value=self.root))
        self.record = {**IDENTITY, "pid": "543", "transport": "local", "endpoint": str(self.root / "socket")}
        self.write_record()

    def write_record(self):
        (self.root / "app-demo.json").write_text(json.dumps(self.record), encoding="utf-8")

    def test_discover_ignores_stale_files(self):
        (self.root / "app-stale.json").write_bytes(b"{")
        self.assertEqual(list(discover()), [HELLO])
        self.assertTrue(self.stream.closed)
        self.assertTrue((self.root / "app-stale.json").exists())

    def test_discovery_does_not_hide_transport_or_directory_failures(self):
        missing = self.root / "not-installed" / "transport.dll"
        self.open.side_effect = open_stream
        with patch.dict(os.environ, VINC_CONTROL_TRANSPORT=str(missing)):
            with self.assertRaises(ControlError) as error:
                list(discover())
            self.assertEqual(error.exception.reason, "transport_unavailable")
            output = io.StringIO()
            with redirect_stderr(output):
                self.assertEqual(main(["list"]), 2)
            self.assertEqual(json.loads(output.getvalue())["error"]["reason"], "transport_unavailable")
            self.assertNotIn(str(missing), output.getvalue())
        with patch.object(Path, "iterdir", side_effect=PermissionError):
            with self.assertRaises(ControlError) as error:
                list(discover())
            self.assertEqual(error.exception.reason, "discovery_failed")

    def test_missing_app_and_stale_endpoint(self):
        with self.assertRaises(ControlError) as error:
            connect("absent")
        self.assertEqual(error.exception.reason, "app_unavailable")
        self.open.assert_not_called()
        self.open.side_effect = ConnectionRefusedError
        self.assertEqual(list(discover()), [])
        self.open.side_effect = TimeoutError
        with self.assertRaises(ControlError) as error:
            list(discover())
        self.assertEqual(error.exception.reason, "timeout")

    def test_discovery_shares_one_deadline_across_multiple_apps(self):
        other = {**self.record, "name": "second"}
        (self.root / "app-second.json").write_text(json.dumps(other), encoding="utf-8")
        with patch("time.monotonic", return_value=100) as clock:
            apps = discover(timeout=2, total_timeout=3)
            self.assertEqual(next(apps), HELLO)
            self.assertEqual(self.open.call_args.args[1], 102)
            clock.return_value = 103
            with self.assertRaises(ControlError) as error:
                next(apps)
            self.assertEqual(error.exception.reason, "timeout")
            self.open.assert_called_once()

    def test_no_write_if_lock_wait_expires(self):
        with connect("demo") as app:
            with app._connection._lock:
                with self.assertRaises(ControlError) as error:
                    app._query("app.shutdown", {}, deadline_after(0.001))
                self.assertEqual(error.exception.reason, "timeout")
                self.assertEqual(len(self.stream.sent), 1)
            self.stream.script.append({"state": "running"})
            self.assertEqual(app.info()["state"], "running")

    def test_query_timeout_closes_stream(self):
        self.stream.script.append(TimeoutError())
        with connect("demo") as app:
            with self.assertRaises(ControlError) as error:
                app.info()
            self.assertEqual(error.exception.reason, "timeout")
            self.assertTrue(self.stream.closed)
            with self.assertRaises(ControlError) as error:
                app.info()
            self.assertEqual(error.exception.reason, "connection_lost")
            self.assertEqual(len(self.stream.sent), 2)

    def test_operation_changed_mid_or_method_is_unconfirmed(self):
        for change in ({"method": "module.start"}, {"mid": "10"}):
            stream = FakeStream()
            self.open.return_value = stream
            ack = {"operationId": "one", "method": "module.command", "mid": "9", "state": "accepted"}
            stream.script.extend([{"modules": [CAMERA], "next": None}, ack,
                                  {**ack, **change, "state": "succeeded"}])
            with connect("demo") as app:
                op = app.module("cam").command("status", operation_id="one")
                with self.assertRaises(Unconfirmed) as error:
                    op.wait()
                self.assertEqual(error.exception.operation_id, "one")
                self.assertEqual(error.exception.__cause__.reason, "invalid_response")
                self.assertTrue(stream.closed)
                self.assertEqual([r["method"] for r in stream.sent[2:]], ["module.command", "operation.get"])

    def test_cli_invalid_arguments_are_json(self):
        for args in (["demo", "invalid"], ["--timeout", "nan", "list"],
                     ["demo", "topics", "--prefix", ""],
                     ["demo", "topics", "--search", "x", "--prefix", "a/"],
                     ["--total-timeout", "1", "demo", "stop", "x"]):
            output = io.StringIO()
            with redirect_stderr(output):
                self.assertEqual(main(args), 2)
            self.assertEqual(json.loads(output.getvalue())["error"]["reason"], "invalid_params")
        self.open.assert_not_called()

    def test_unsupported_announcement_or_replacement_before_connect(self):
        with self.assertRaises(ValueError):
            connect("../demo")
        with self.assertRaises(ProtocolError) as error:
            connect("demo", app_instance_id="generation-b")
        self.assertEqual(error.exception.reason, "app_instance_changed")
        self.record["apiVersion"] = "2.0"
        self.write_record()
        with self.assertRaises(ProtocolError) as error:
            connect("demo")
        self.assertEqual(error.exception.reason, "protocol_mismatch")
        self.open.assert_not_called()

    def test_replaced_listener(self):
        self.stream.script[0] = {**HELLO, "appInstanceId": "generation-b"}
        with self.assertRaises(ProtocolError):
            connect("demo")
        self.assertTrue(self.stream.closed)

    def test_unsupported_method_not_sent(self):
        self.stream.script[0] = {**HELLO, "methods": ["control.discover"]}
        with connect("demo") as app:
            with self.assertRaises(ProtocolError) as error:
                app.shutdown()
            self.assertEqual(error.exception.reason, "unsupported_method")
        self.assertEqual(len(self.stream.sent), 1)

    def test_health_on_legacy_app_no_command_fallback(self):
        self.record["apiVersion"] = "1.0"
        self.write_record()
        legacy = [method for method in METHODS if method != "module.health"]
        self.stream.script[0] = {**HELLO, "apiVersion": "1.0", "methods": legacy}
        self.stream.script.append({"modules": [CAMERA], "next": None})
        with connect("demo") as app:
            camera = app.module("cam")
            self.assertNotIn("health", camera.info)
            with self.assertRaisesRegex(ProtocolError, "does not advertise"):
                camera.health()
        self.assertEqual([r["method"] for r in self.stream.sent], ["control.discover", "module.list"])

    def test_health_snapshot_and_live_query_stay_on_one_mid(self):
        history = {**REPORT, "state": "stopped", "ready": False, "current": False,
                   "health": "unhealthy", "reason": "中斷", "changedAgoMs": str(2**64 - 1)}
        missing = {"code": -32004, "message": "gone", "data": {"reason": "module_not_found", "retryable": False}}
        self.stream.script.extend([
            {"modules": [{**CAMERA, "health": "unknown"}], "next": None},
            {**REPORT, "futureField": True}, history, missing,
        ])
        with connect("demo") as app:
            camera = app.module("cam")
            self.assertEqual(camera.health()["health"], "healthy")
            self.assertEqual(camera.health(), history)
            self.assertEqual(camera.info["health"], "unknown")
            with self.assertRaises(RequestError) as exc:
                camera.health()
            self.assertEqual(exc.exception.reason, "module_not_found")
        self.assertEqual([(r["method"], r["params"]) for r in self.stream.sent[2:]],
                         [("module.health", {"mid": "9"})] * 3)

    def test_invalid_health_data(self):
        invalid = [{"mid": "10"}, {"health": True}, {"reason": 0}, {"current": "yes"},
                   {"changedAgoMs": 0}, {"changedAgoMs": "-1"}, {"changedAgoMs": str(2**64)},
                   {"changedAgoMs": None}, {"current": False},
                   {"state": "failed", "ready": False, "current": True}]
        self.stream.script.append({"modules": [CAMERA], "next": None})
        with connect("demo") as app:
            camera = app.module("cam")
            for change in invalid:
                with self.subTest(change=change):
                    self.stream.script.append({**REPORT, **change})
                    with self.assertRaises(ProtocolError):
                        camera.health()

    def test_unreported_and_explicit_unknown(self):
        initial = {**REPORT, "health": "unknown", "reason": None, "changedAgoMs": None, "current": False}
        withdrawn = {**initial, "changedAgoMs": "0", "current": True}
        self.stream.script.extend([{"modules": [CAMERA], "next": None}, initial, withdrawn])
        with connect("demo") as app:
            camera = app.module("cam")
            self.assertEqual(camera.health(), initial)
            self.assertEqual(camera.health(), withdrawn)

    def test_cli_health_returns_a_query_even_when_unhealthy(self):
        report = {**REPORT, "health": "unhealthy"}
        self.stream.script.extend([{"modules": [CAMERA], "next": None}, report])
        output = io.StringIO()
        with redirect_stdout(output):
            code = main(["demo", "health", "cam"])
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(output.getvalue()), report)
        self.assertEqual(self.stream.sent[1]["params"], {"name": "cam", "state": "running", "includeSystem": True})
        self.assertEqual(self.stream.sent[-1]["params"], {"mid": "9"})

    def test_cli_topic_prefix_reuses_filters_across_empty_pages(self):
        self.stream.script[0] = {**HELLO, "features": {"topicPrefix": True}}
        row = {"name": "影像/左", "schema": "42"}
        self.stream.script.extend([{"topics": [], "next": "go"}, {"topics": [row], "next": None}])
        output = io.StringIO()
        with redirect_stdout(output):
            code = main(["--total-timeout", "5", "demo", "topics", "--prefix", "影像/", "--schema", "42"])
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(output.getvalue()), [row])
        filters = {"prefix": "影像/", "schema": "42"}
        self.assertEqual([r["params"] for r in self.stream.sent[1:]], [filters, {**filters, "cursor": "go"}])

    def test_cli_does_not_send_prefix_to_unaware_app(self):
        output = io.StringIO()
        with redirect_stderr(output):
            self.assertEqual(main(["demo", "topics", "--prefix", "camera/"]), 2)
        self.assertEqual(json.loads(output.getvalue())["error"]["reason"], "unsupported_feature")
        self.assertEqual([r["method"] for r in self.stream.sent], ["control.discover"])

    def test_empty_page_and_exact_filters(self):
        self.stream.chunk = 1
        self.stream.script.extend([{"topics": [], "next": "go"}, {"topics": [{"name": "目標"}], "next": None}])
        with connect("demo") as app:
            rows = list(app.topics(search="目", schema="1099511627776"))
        self.assertEqual(rows, [{"name": "目標"}])
        self.assertEqual(self.stream.sent[-1]["params"], {"search": "目", "schema": "1099511627776", "cursor": "go"})

    def test_description_keeps_both_roles(self):
        identity = {"topic": "!/a/b/frame", "kind": "dedicated", "schema": "42"}
        self.stream.script.extend([
            {**identity, "publishers": [{"mid": "1"}], "subscribers": [], "next": "A"},
            {**identity, "publishers": [], "subscribers": [{"mid": "3"}], "next": None},
        ])
        with connect("demo") as app:
            result = app.topic("!/a/b/frame").describe()
        self.assertEqual(result, {**identity, "publishers": [{"mid": "1"}],
                                  "subscribers": [{"mid": "3"}], "next": None})

    def test_repeated_cursor(self):
        self.stream.script.extend([{"topics": [], "next": "loop"}] * 2)
        with connect("demo") as app:
            with self.assertRaises(ProtocolError):
                list(app.topics())

    def test_module_bound_once_and_verbatim_arguments(self):
        args = ["cam", "", "a b", '"', "中文\n原樣"]
        self.stream.script.extend([
            {"modules": [CAMERA], "next": None},
            {"operationId": "same", "mid": "9", "state": "accepted"},
            {"operationId": "same", "mid": "9", "state": "running"},
            {"operationId": "same", "mid": "9", "state": "failed", "returnCode": 23, "data": {}, "error": None},
        ])
        with connect("demo") as app:
            camera = app.module("cam")
            self.assertTrue(camera.ready)
            result = camera.command(*args, operation_id="same").wait()
        self.assertEqual(result.return_code, 23)
        self.assertEqual(result.state, "failed")
        self.assertEqual(result.data, {})
        self.assertEqual(self.stream.sent[2]["params"], {
            "operationId": "same", "appInstanceId": "generation-a", "mid": "9", "args": args})
        self.assertEqual([r["method"] for r in self.stream.sent[3:]], ["operation.get", "operation.get"])
        self.assertEqual(len({r["id"] for r in self.stream.sent}), 5)

    def test_server_error_uses_machine_code(self):
        error = {"code": -32007, "message": "找不到", "data": {"reason": "operation_unknown", "retryable": False}}
        self.stream.script.extend([error, {"state": "running"}])
        with connect("demo") as app:
            with self.assertRaises(RequestError) as context:
                app.operation("forgotten")
            self.assertEqual(app.info()["state"], "running")
        self.assertEqual(context.exception.error, error)
        self.assertEqual(context.exception.reason, "operation_unknown")
        self.assertFalse(context.exception.retryable)

    def test_internal_reply_loss_preserves_operation_id(self):
        error = {"code": -32008, "message": "timeout",
                 "data": {"reason": "timeout", "retryable": False, "outcomeUnknown": True}}
        self.stream.script.extend([error, {"state": "running"}])
        with connect("demo") as app:
            with self.assertRaises(Unconfirmed) as context:
                app.start("sample", operation_id="check-before-retry")
            self.assertEqual(context.exception.operation_id, "check-before-retry")
            self.assertEqual(app.info()["state"], "running")
        self.assertEqual(len(self.stream.sent), 3)

    def test_rejected_poll_preserves_accepted_operation(self):
        error = {"code": -32009, "message": "busy", "data": {"reason": "busy", "retryable": True}}
        self.stream.script.extend([
            {"operationId": "original", "state": "accepted"},
            error,
            {"operationId": "original", "state": "succeeded"},
        ])
        with connect("demo") as app:
            operation = app.param.save(operation_id="original")
            with self.assertRaises(Unconfirmed) as context:
                operation.wait()
            exc = context.exception
            self.assertEqual((exc.app_instance_id, exc.operation_id), ("generation-a", "original"))
            self.assertIsInstance(exc.__cause__, RequestError)
            self.assertEqual(exc.__cause__.error, error)
            self.assertEqual(app.operation(exc.operation_id).state, "succeeded")
        self.assertEqual([r["method"] for r in self.stream.sent[1:]],
                         ["param.save", "operation.get", "operation.get"])

    def test_no_retry_on_partial_answer(self):
        self.stream.script.append(b'{"jsonrpc":')
        with connect("demo") as app:
            with self.assertRaises(Unconfirmed) as context:
                app.start("sample")
            self.assertTrue(self.stream.closed)
        self.assertEqual(context.exception.operation_id, self.stream.sent[1]["params"]["operationId"])
        self.assertEqual(context.exception.app_instance_id, "generation-a")
        self.assertEqual(len(self.stream.sent), 2)

    def test_ack_mismatch(self):
        self.stream.script.append({"state": "accepted", "operationId": "other"})
        with connect("demo") as app:
            with self.assertRaises(Unconfirmed) as context:
                app.start("sample", operation_id="mine")
            self.assertTrue(self.stream.closed)
        self.assertEqual(context.exception.operation_id, "mine")

    def test_wait_timeout_is_local(self):
        self.stream.script.extend([{"state": "accepted", "operationId": "op"}, TimeoutError()])
        with connect("demo") as app:
            operation = app.param.save(operation_id="op")
            with self.assertRaises(Unconfirmed) as context:
                operation.wait()
        self.assertEqual(operation.state, "accepted")
        self.assertEqual(context.exception.operation_id, "op")
        self.assertEqual([r["method"] for r in self.stream.sent], ["control.discover", "param.save", "operation.get"])

    def test_bad_json_not_sent(self):
        with connect("demo") as app:
            with self.assertRaises(ValueError):
                app.param.set("a.b", "double", float("inf"))
            with self.assertRaises(ValueError):
                app.start("sample", ["a" * MAX_REQUEST])
            with self.assertRaises(TypeError):
                app.start("sample", "not a list")
        self.assertEqual(len(self.stream.sent), 1)

    def test_parameter_wire_types(self):
        inputs = [("uint64", 2**64 - 1, str(2**64 - 1)), ("int32", -9, -9),
                  ("float", "nan", "nan"), ("string", "42", "42"), ("bool", False, False)]
        with connect("demo") as app:
            for kind, value, expected in inputs:
                self.stream.script.append({"operationId": kind, "state": "succeeded"})
                app.param.set("a.b", kind, value, operation_id=kind)
                self.assertEqual(self.stream.sent[-1]["params"]["value"], expected)

    def test_invalid_framing_closes_session(self):
        invalid = [
            b'{"jsonrpc":"2.0","id":3,"result":{}}',
            b'{"jsonrpc":"2.0","id":2,"result":{},"error":{}}',
            b'{"jsonrpc":"2.0","id":2,"id":2,"result":{}}',
            b'{"jsonrpc":"2.0","id":2,"result":{"n":1e999}}',
            b'{"jsonrpc":"2.0","id":2,"result":{"x":"\xff"}}',
            b"x" * (MAX_REPLY + 1),
        ]
        for reply in invalid:
            with self.subTest(reply=reply[:60]):
                stream = FakeStream()
                self.open.return_value = stream
                stream.script.append(reply + b"\n")
                with connect("demo") as app:
                    with self.assertRaises(ProtocolError):
                        app.info()
                    self.assertTrue(stream.closed)

    def test_cli_failure_preserves_reply(self):
        self.stream.script.extend([
            {"modules": [CAMERA], "next": None},
            {"operationId": "cmd", "mid": "9", "state": "failed", "returnCode": 1, "data": {"reason": "invalid"}},
        ])
        output = io.StringIO()
        with redirect_stdout(output):
            code = main(["--operation-id", "cmd", "--app-instance-id", "generation-a",
                         "demo", "command", "cam", "sensor", "--help", ""])
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(output.getvalue())["data"]["reason"], "invalid")
        self.assertEqual(self.stream.sent[-1]["params"]["args"], ["sensor", "--help", ""])

    def test_cli_unconfirmed_and_recovery_ids(self):
        self.stream.script.append(TimeoutError())
        output = io.StringIO()
        with redirect_stderr(output):
            code = main(["demo", "shutdown"])
        self.assertEqual(code, 3)
        result = json.loads(output.getvalue())["error"]
        self.assertEqual(result["appInstanceId"], "generation-a")
        self.assertEqual(result["operationId"], self.stream.sent[-1]["params"]["operationId"])

    def test_cli_failed_poll_retains_generated_id_and_error(self):
        error = {"code": -32012, "message": "closing", "data": {"reason": "app_closing", "retryable": False}}
        self.stream.script.extend([{"operationId": "generated", "state": "running"}, error])
        output = io.StringIO()
        with patch("vinc_pytools.client.uuid.uuid4", return_value="generated"), redirect_stderr(output):
            code = main(["demo", "start", "sample"])
        self.assertEqual(code, 3)
        result = json.loads(output.getvalue())["error"]
        self.assertEqual(result["reason"], "unconfirmed")
        self.assertEqual(result["appInstanceId"], "generation-a")
        self.assertEqual(result["operationId"], "generated")
        self.assertEqual(result["requestError"], error)
        self.assertEqual([r["method"] for r in self.stream.sent[1:]], ["module.start", "operation.get"])

    def test_cli_rejected_submission_is_not_an_unconfirmed_poll(self):
        error = {"code": -32009, "message": "busy", "data": {"reason": "busy", "retryable": True}}
        self.stream.script.append(error)
        output = io.StringIO()
        with redirect_stderr(output):
            code = main(["demo", "start", "sample"])
        self.assertEqual(code, 2)
        self.assertEqual(json.loads(output.getvalue())["error"], error)
        self.assertEqual([r["method"] for r in self.stream.sent[1:]], ["module.start"])

    def test_transport_rejects_invalid_inputs(self):
        with self.assertRaises(ControlError) as caught:
            remaining(time.monotonic() - 1)
        self.assertEqual(caught.exception.reason, "timeout")
        with self.assertRaises(ValueError):
            open_stream("relative", deadline_after(1))
        with patch.dict(os.environ, VINC_CONTROL_TRANSPORT="relative"):
            with self.assertRaises(ControlError) as caught:
                open_stream(str(self.root / "socket"), deadline_after(1))
            self.assertEqual(caught.exception.reason, "transport_unavailable")


if __name__ == "__main__":
    unittest.main(verbosity=2)
