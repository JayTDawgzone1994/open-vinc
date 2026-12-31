"""Exercise the public single-page and automatic Control readers on the same byte stream."""

import unittest
from unittest.mock import patch

from test_client import CAMERA, REPORT, FakeStream
from vinc_pytools import App, ControlError, ProtocolError, RequestError
from vinc_pytools.protocol import Connection


CATALOG = {"mid": "9", "acceptsCommandArgs": True, "commandDescriptionsComplete": False,
           "commands": [{"path": ["read"]}], "next": None}
TOPIC = {"topic": "camera/frame", "schema": "42", "kind": "local", "publishers": [],
         "subscribers": [], "next": None}


class PageTest(unittest.TestCase):
    def setUp(self):
        self.stream = FakeStream()
        discovery = {**self.stream.script.popleft(), "features": {"topicPrefix": True}}
        self.app = self.enterContext(App(Connection(self.stream), discovery, timeout=5))

    def test_one_exchange_per_page_and_exact_filters(self):
        camera = {**CAMERA, "type": "Camera"}
        params = {"name": "cam", "type": "Camera", "state": "running", "includeSystem": False}
        cases = [
            ("module.types", self.app.types_page, {"include_system": True},
             {"includeSystem": True}, {"types": []}),
            ("module.list", self.app.modules_page,
             {"name": "cam", "module_type": "Camera", "state": "running"}, params, {"modules": [camera]}),
            ("module.describe", self.app.module_describe_page, {"mid": "9"}, {"mid": "9"}, CATALOG),
            ("topic.list", self.app.topics_page, {"search": "目", "schema": "42"},
             {"search": "目", "schema": "42"}, {"topics": []}),
            ("topic.list", self.app.topics_page, {"prefix": "目/", "schema": "42"},
             {"prefix": "目/", "schema": "42"}, {"topics": []}),
            ("topic.describe", self.app.topic(TOPIC["topic"]).describe_page, {}, {"topic": TOPIC["topic"]}, TOPIC),
            ("param.list", self.app.param.list_page, {"search": "cam."}, {"search": "cam."}, {"params": []}),
        ]
        for method, call, kwargs, filters, body in cases:
            with self.subTest(method=method):
                first = {**body, "next": "opaque+token", "futureField": 1}
                last = {**body, "next": None}
                self.stream.script.extend([first, last])
                before = len(self.stream.sent)
                page = call(**kwargs)
                self.assertEqual(page, first)
                self.assertEqual(len(self.stream.sent), before + 1)
                self.assertEqual(call(cursor=page["next"], **kwargs), last)
                self.assertEqual([(r["method"], r["params"]) for r in self.stream.sent[before:]],
                                 [(method, filters), (method, {**filters, "cursor": first["next"]})])

    def test_topic_prefix_requires_explicit_support_without_fallback(self):
        self.assertTrue(self.app.supports_topic_prefix)
        for features in (None, [], {}, {"topicPrefix": False}, {"topicPrefix": 1}, {"topicPrefix": "true"}):
            with self.subTest(features=features):
                self.app.discovery["features"] = features
                self.assertFalse(self.app.supports_topic_prefix)
                with self.assertRaises(ProtocolError) as error:
                    self.app.topics_page(prefix="camera/")
                self.assertEqual(error.exception.reason, "unsupported_feature")
        self.assertEqual(self.stream.sent, [])

    def test_topic_prefix_rejects_unrelated_rows(self):
        for name in ("rear/camera/frame", "Camera/frame", None):
            self.stream.script.append({"topics": [{"name": name}], "next": None})
            with self.assertRaises(ProtocolError):
                list(self.app.topics(prefix="camera/"))

    def test_direct_mid_does_not_resolve_names_or_call_commands(self):
        high = str(2**63 - 2)
        history = {**REPORT, "mid": high, "state": "stopped", "ready": False, "current": False}
        description = {**CATALOG, "mid": high, "acceptsCommandArgs": False, "commands": []}
        self.stream.script.extend([history, description])
        self.assertEqual(self.app.module_health(high), history)
        self.assertEqual(self.app.module_describe_page(high), description)
        self.assertEqual([(r["method"], r["params"]) for r in self.stream.sent],
                         [("module.health", {"mid": high}), ("module.describe", {"mid": high})])

    def test_invalid_inputs_do_not_send(self):
        for mid in ("", "0", "01", "-1", "９", 7, True, str(2**63 - 1), "9" * 10000):
            with self.assertRaises(ValueError):
                self.app.module_health(mid)
            with self.assertRaises(ValueError):
                self.app.module_describe_page(mid)
            with self.assertRaises(ValueError):
                self.app.modules_page(mid=mid)
        for cursor in ("", True, 1, []):
            with self.assertRaises(ValueError):
                self.app.topics_page(cursor=cursor)
        for filters in ({"prefix": ""}, {"prefix": False}, {"prefix": "a\0b"},
                        {"prefix": "a/", "search": ""}, {"prefix": "a/", "search": "b"}):
            with self.assertRaises(ValueError):
                self.app.topics_page(**filters)
            with self.assertRaises(ValueError):
                list(self.app.topics(**filters))
        for timeout in (0, -1, float("nan"), float("inf")):
            with self.assertRaises(ValueError):
                list(self.app.types(total_timeout=timeout))
        self.assertEqual(self.stream.sent, [])

    def test_wrong_identities_and_malformed_pages_fail_before_use(self):
        for mid in ("10", "09", 9, ""):
            self.stream.script.append({"modules": [{**CAMERA, "mid": mid}], "next": None})
            with self.assertRaises(ProtocolError):
                self.app.modules_page(mid="9")
        self.stream.script.extend([{**REPORT, "mid": "10"}, {**CATALOG, "mid": "10"},
                                   {**TOPIC, "topic": "other"}])
        with self.assertRaises(ProtocolError):
            self.app.module_health("9")
        with self.assertRaises(ProtocolError):
            self.app.module_describe_page("9")
        with self.assertRaises(ProtocolError):
            self.app.topic("camera/frame").describe_page()
        for page in ({"topics": []}, {"next": None}, {"topics": [1], "next": None},
                     {"topics": [], "next": ""}, {"topics": [], "next": False}):
            self.stream.script.extend([page, page])
            with self.assertRaises(ProtocolError):
                self.app.topics_page()
            with self.assertRaises(ProtocolError):
                list(self.app.topics())

    def test_cursor_rejection_does_not_restart_scan(self):
        error = {"code": -32016, "message": "expired", "data": {"reason": "invalid_cursor", "retryable": False}}
        self.stream.script.extend([{"params": [], "next": "a"}, error])
        with self.assertRaises(RequestError) as caught:
            list(self.app.param.list(search="x"))
        self.assertEqual(caught.exception.reason, "invalid_cursor")
        self.assertEqual([r["params"] for r in self.stream.sent], [{"search": "x"}, {"search": "x", "cursor": "a"}])

    def test_cursor_cannot_repeat_even_after_empty_pages(self):
        self.stream.script.extend({"types": [], "next": cursor} for cursor in ("a", "b", "a"))
        with self.assertRaises(ProtocolError):
            list(self.app.types())
        self.stream.script.append({"types": [], "next": "a"})
        with self.assertRaises(ProtocolError):
            self.app.types_page(cursor="a")

    def test_module_generation_and_description(self):
        self.stream.script.extend([{"modules": [CAMERA], "next": "a"},
                                   {"modules": [{**CAMERA, "mid": "10"}], "next": None}])
        old, replacement = self.app.modules(name="cam", total_timeout=5)
        self.assertEqual((old.mid, replacement.mid), ("9", "10"))
        second = {"path": ["write"]}
        self.stream.script.extend([CATALOG, {**CATALOG, "next": "b"}, {**CATALOG, "commands": [second]}])
        self.assertEqual(old.describe_page(), CATALOG)
        self.assertEqual(old.describe(total_timeout=5), {**CATALOG, "commands": [*CATALOG["commands"], second]})
        self.assertEqual([r["params"] for r in self.stream.sent[2:]],
                         [{"mid": "9"}, {"mid": "9"}, {"mid": "9", "cursor": "b"}])

    def test_auto_pages_reject_non_increasing_mid(self):
        self.stream.script.extend([{"modules": [CAMERA], "next": "a"}, {"modules": [], "next": "b"},
                                   {"modules": [CAMERA], "next": None}])
        with self.assertRaises(ProtocolError):
            list(self.app.modules())

    def test_description_does_not_merge_different_snapshots(self):
        self.stream.script.append({"modules": [CAMERA], "next": None})
        camera = self.app.module("cam")
        topic = self.app.topic(TOPIC["topic"])
        for target, first, change in ((camera, CATALOG, {"mid": "11"}),
                                      (camera, CATALOG, {"acceptsCommandArgs": False}),
                                      (camera, CATALOG, {"commandDescriptionsComplete": True}),
                                      (topic, TOPIC, {"schema": "43"})):
            self.stream.script.extend([{**first, "next": "a"}, {**first, **change}])
            with self.assertRaises(ProtocolError):
                target.describe()

    def test_total_deadline_applies_between_pages_without_sending_after_expiry(self):
        self.stream.script.extend([{"topics": [{"name": "x"}], "next": "a"},
                                   {"topics": [{"name": "y"}], "next": None}])
        with patch("time.monotonic", return_value=100.0) as clock:
            rows = self.app.topics(total_timeout=2)
            clock.return_value = 110.0
            self.assertEqual(next(rows), {"name": "x"})
            clock.return_value = 112.0
            with self.assertRaises(ControlError) as caught:
                next(rows)
            self.assertEqual(caught.exception.reason, "timeout")
            self.assertEqual(len(self.stream.sent), 1)
            self.assertEqual(self.app.topics_page(cursor="a")["topics"], [{"name": "y"}])

    def test_description_uses_earlier_of_exchange_and_total_deadline(self):
        self.stream.script.extend([{**TOPIC, "next": "a"}, TOPIC])
        deadlines = []
        send = self.stream.sendall
        with patch("time.monotonic", return_value=100.0) as clock:
            def advance(data, deadline):
                deadlines.append(deadline)
                send(data, deadline)
                clock.return_value += 2.0

            self.stream.sendall = advance
            self.assertEqual(self.app.topic(TOPIC["topic"]).describe(total_timeout=6), TOPIC)
        self.assertEqual(deadlines, [105.0, 106.0])


if __name__ == "__main__":
    unittest.main(verbosity=2)
