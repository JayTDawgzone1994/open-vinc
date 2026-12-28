"""VINC Python Module SDK. Importing this package creates no framework session."""
from enum import Enum
import sys
from . import _build

if sys.version_info[0] != 3 or sys.version_info[:2] < _build.MINIMUM_VERSION:
    raise ImportError(
        f"VINC requires Python >= {'.'.join(map(str, _build.MINIMUM_VERSION))} and < 4; "
        f"found {sys.version.split()[0]} at {sys.executable}. Select a compatible interpreter."
    )

if sys.platform == "win32" and _build.MSVC_RUNTIME:
    from ._windows_runtime import prepare as _prepare_runtime
    _prepare_runtime(_build.MSVC_RUNTIME_MODE)
    del _prepare_runtime

from ._native import CommandReply, Error, ErrorRecord, Health, NativeError, PumpOptions, PumpStats
from ._native import error_to_string, format_utc
from ._native import messages, message_bus, param, log, rpc

# Public package aliases for the statically bound extension submodules.
for _name in ("messages", "message_bus", "param", "log", "rpc"):
    sys.modules[f"{__name__}.{_name}"] = globals()[_name]
del _name


def make_message(message_type):
    """Create an independently owned local message of a compiled Ribosome type."""
    if not isinstance(message_type, type) or not hasattr(message_type, "_advertise"):
        raise TypeError("expected a compiled VINC message type")
    return message_type()


def make_rpc_messages(request_type, response_type):
    """Create independent local request/response messages for synchronous RPC."""
    return rpc.RpcMessages(request_type, response_type)


class VincError(Exception):
    """A failed VINC operation, including the original structured cause chain."""

    def __init__(self, error):
        self.error = error
        super().__init__(error_to_string(error))


class RunMode(Enum):
    FrameworkLoop = 0
    Manual = 1


class BaseModule:
    """Subclass with an explicit mode; VINC alone attaches the native Context."""

    def __init_subclass__(cls, *, mode, pump_options=None, **kwargs):
        super().__init_subclass__(**kwargs)
        if not isinstance(mode, RunMode):
            raise TypeError("mode must be vinc.RunMode")
        if pump_options is not None and not isinstance(pump_options, PumpOptions):
            raise TypeError("pump_options must be vinc.PumpOptions")
        if mode is RunMode.Manual and pump_options is not None:
            raise TypeError("Manual passes PumpOptions to context.pumpLoop(options)")
        cls._vinc_mode = mode
        cls._vinc_pump_options = pump_options if pump_options is not None else PumpOptions()
        if mode is RunMode.FrameworkLoop and "main" in cls.__dict__:
            raise TypeError("FrameworkLoop owns main(); use Manual to implement it")

    @property
    def context(self):
        return self._vinc_context

    def get_mid(self):
        return self.context.get_mid()

    def get_module_name(self):
        return self.context.get_module_name()

    def on_name(self, args):
        # args is mutable; consume only our explicit naming option.
        if "--name" not in args:
            raise ValueError("Python Modules require --name <instance>; no automatic suffix")
        index = args.index("--name")
        if index + 1 >= len(args):
            raise ValueError("--name requires an instance name")
        name = args[index + 1]
        del args[index:index + 2]
        return name

    def on_start(self, args):
        pass

    def main(self):
        raise NotImplementedError("Manual Modules must implement main()")

    def on_stop(self):
        pass

    def module_interface(self, args):
        print("No commands implemented")
        return 1

    def module_autoComplete(self, args):
        return []
