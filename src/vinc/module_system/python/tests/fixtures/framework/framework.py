import vinc
import time

STOP_WAIT_SECONDS = 0.01


class Module(vinc.BaseModule, mode=vinc.RunMode.FrameworkLoop):
    def on_start(self, args):
        self.mode = args[0] if args else "normal"
        if self.mode == "start-error":
            raise ValueError("python start failure fixture")
        self.context.commands.describe(["sensor", "status"], "Read sensor status")
        self.context.commands.describe(["exposure"], "Set exposure", [
            {"name": "value", "type": "int32", "required": True, "minimum": 1, "maximum": 500}
        ])
        print(f"PYTHON_READY {self.get_module_name()} {self.get_mid()}")

    def module_interface(self, args):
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
        if self.mode == "stop-error":
            raise ValueError("python stop failure fixture")
        if self.mode == "stop-block":
            while True:
                time.sleep(STOP_WAIT_SECONDS)
        print("PYTHON_STOPPED")

    def __del__(self):
        # Native teardown revokes Context before releasing this Python object.
        try:
            self.context.get_mid()
        except vinc.VincError:
            print("PYTHON_CONTEXT_REVOKED")
