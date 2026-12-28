import vinc
import time

STOP_WAIT_SECONDS = 0.01
MODULE_ERROR_DOMAIN = 3
INVALID_ARGUMENT = 1
RESOURCES_UNAVAILABLE = 37
REPORT_HEALTH = 72
HEALTH_REASON_BYTES = 256


def verify_health_closed(reporter):
    try:
        reporter.report(vinc.Health.Unhealthy, "outside_lifetime")
    except vinc.VincError as error:
        assert error.error.domain == MODULE_ERROR_DOMAIN
        assert error.error.operation == REPORT_HEALTH
        return error.error.code
    raise AssertionError("health accepted a report outside the active lifetime")


def verify_health_inputs(reporter):
    too_many_bytes = "等" * (HEALTH_REASON_BYTES // len("等".encode("utf-8")) + 1)
    for reason in ("a\0b", "\ud800", "x" * (HEALTH_REASON_BYTES + 1), too_many_bytes):
        try:
            reporter.report(vinc.Health.Degraded, reason)
        except vinc.VincError as error:
            assert error.error.domain == MODULE_ERROR_DOMAIN
            assert error.error.operation == REPORT_HEALTH
            assert error.error.code == INVALID_ARGUMENT
        else:
            raise AssertionError("invalid health reason accepted")
    for args in ((1,), ("healthy",), (vinc.Health.Healthy, b"text"), (vinc.Health.Healthy, None)):
        try:
            reporter.report(*args)
        except TypeError:
            continue
        raise AssertionError("invalid health argument type accepted")


class Module(vinc.BaseModule, mode=vinc.RunMode.FrameworkLoop):
    def on_name(self, args):
        name = super().on_name(args)
        if args == ["health"]:
            # Retain the same handle through binding, normal stop and revocation.
            self.reporter = self.context.health
            verify_health_closed(self.reporter)
        return name

    def on_start(self, args):
        self.mode = args[0] if args else "normal"
        if self.mode == "start-error":
            raise ValueError("python start failure fixture")
        if self.mode == "health":
            result = self.reporter.report(vinc.Health.Healthy, "等待來源")
            assert result is None
            verify_health_inputs(self.reporter)
        self.context.commands.describe(["sensor", "status"], "Read sensor status")
        self.context.commands.describe(["exposure"], "Set exposure", [
            {"name": "value", "type": "int32", "required": True, "minimum": 1, "maximum": 500}
        ])
        print(f"PYTHON_READY {self.get_module_name()} {self.get_mid()}")

    def module_interface(self, args):
        if self.mode == "health":
            if args == ["withdraw"]:
                self.reporter.report(vinc.Health.Unknown)
                return 0
            if args == ["degrade"]:
                self.reporter.report(vinc.Health.Degraded, reason="slow_source")
                return 0
            if args == ["fail-source"]:
                self.reporter.report(vinc.Health.Unhealthy, "source_failed")
                return 0
            if args == ["recover"]:
                self.reporter.report(level=vinc.Health.Healthy)
                return 0
        if args == ["sensor", "status"]:
            return {"samples": [None, False, -1, 0.5, {"last": 2**64 - 1}]}
        if args == ["explicit"]:
            return vinc.CommandReply(return_code=-9, data={"reason": "busy"})
        if args == ["empty"]:
            return {}
        if args == ["late"]:
            try:
                self.context.commands.describe(["late"], "After Ready")
            except vinc.VincError:
                return 12
        if args == ["cyclic"]:
            data = {}
            data["self"] = data
            return data
        if args == ["wrapper-cycle"]:
            import weakref

            class Fields(dict):
                pass

            fields = Fields()
            self.last_fields = weakref.ref(fields)
            reply = vinc.CommandReply(data=fields)
            fields["self"] = reply
            return reply
        if args == ["collected"]:
            import gc
            gc.collect()
            return 0 if self.last_fields() is None else 1
        if args == ["overflow"]:
            return {"too_big": 2**64}
        if args == ["invalid-code"]:
            return vinc.CommandReply(return_code=2**31)
        if args == ["tuple"]:
            return (0, {})
        if args == ["invalid-surrogate"]:
            return {"bad": "\ud800"}
        if args == ["nonfinite"]:
            return {"number": float("nan")}
        if args == ["oversized"]:
            return {"text": "a" * 16384}
        if args == ["bool"]:
            return True
        if args == ["invalid-field"]:
            return {1: "bad key"}
        if args == ["bad-data"]:
            return vinc.CommandReply(data=["not", "object"])
        if args == ["status"]:
            return 42
        if args == ["caught"]:
            try:
                self.context.pumpOnce()
            except vinc.VincError as error:
                assert error.error.domain == 3
                assert error.error.code == 18
                assert error.error.operation == 52
                assert "busy" in str(error).lower() or "outstanding" in str(error).lower()
                return 17
        if args == ["crash"]:
            raise RuntimeError("python command failure fixture")
        if args == ["escape-vinc"]:
            self.context.pumpOnce()
        if args == ["block"]:
            while True:
                pass
        return 1

    def module_autoComplete(self, args):
        return ["status", "caught", "crash", "block"]

    def on_stop(self):
        if self.mode == "health":
            verify_health_closed(self.reporter)
            print("PYTHON_HEALTH_STOP_CLOSED")
        if self.mode == "stop-error":
            raise ValueError("python stop failure fixture")
        if self.mode == "stop-block":
            while True:
                time.sleep(STOP_WAIT_SECONDS)
        print("PYTHON_STOPPED")

    def __del__(self):
        # Native teardown revokes Context before releasing this Python object.
        if hasattr(self, "reporter") and verify_health_closed(self.reporter) == RESOURCES_UNAVAILABLE:
            print("PYTHON_HEALTH_REVOKED")
        try:
            self.context.get_mid()
        except vinc.VincError:
            print("PYTHON_CONTEXT_REVOKED")
