#include <vinc/python/detail/bridge.hpp>
#include <pybind11/stl.h>
#include <vinc/module/detail/module_runtime.hpp>
#include <vinc/module/detail/module_object.hpp>
#include <vinc/module/detail/module_protocol.hpp>
#include <vinc/module/error.hpp>
#include <vinc/module/health.hpp>
#include <vinc/config.hpp>
#include <vinc/time.hpp>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <optional>

namespace py = pybind11;
namespace vinc::python {
using module_system::ErrorCode;
using module_system::ErrorOperation;

Error report_exception(py::error_already_set& exception, ErrorOperation operation,
                       std::string_view name, MID mid) {
    Error error{ErrorCode::PythonException, operation};
    // Preserve VINC's structured cause when an uncaught SDK exception escapes.
    auto type = py::module_::import("vinc").attr("VincError");
    if (exception.matches(type)) {
        error = wrap_error(ErrorCode::PythonException, operation,
                           exception.value().attr("error").cast<Error>());
    }

    std::string_view text(exception.what());
    std::cerr << "Python Module " << name << " MID=" << mid << ":\n"
              << text.substr(0, config::python_traceback_bytes);
    if (text.size() > config::python_traceback_bytes) {
        std::cerr << "\n[traceback truncated]";
    }

    std::cerr << '\n' << std::flush;
    return error;
}

void require_none(const py::object& result) {
    if (!result.is_none()) {
        throw py::type_error("Lifecycle hooks return None; raise an exception on failure");
    }
}

class PythonModule final : public detail::ModuleObject {
    py::object instance_;
    bool manual_ = false;
    PumpOptions pump_options_;
    std::shared_ptr<ContextState> state_ = std::make_shared<ContextState>();

    template <class T, class Function>
    Result<T> invoke(ErrorOperation operation, Function&& function) {
        py::gil_scoped_acquire gil;
        try {
            if constexpr (std::is_void_v<T>) {
                function();
                return {};
            } else {
                return function();
            }
        } catch (py::error_already_set& error) {
            return std::unexpected(report_exception(error, operation, get_module_name(), get_mid()));
        } catch (const py::builtin_exception& error) {
            error.set_error();
            py::error_already_set converted;
            return std::unexpected(report_exception(converted, operation, get_module_name(), get_mid()));
        }
    }

public:
    PythonModule() {
        state_->module = this;
        state_->context = &context;
    }

    ~PythonModule() override {
        // Runtime calls destruction without the GIL. Let outstanding Python
        // pump calls reacquire it and unwind before invalidating their pointer.
        state_->revoke();
        py::gil_scoped_acquire gil;
        clear_resources(state_);
        instance_ = py::object{};
    }

    Result<void> initialize(const py::object& type) {
        return invoke<void>(ErrorOperation::ConstructModule, [&] {
            auto sdk = py::module_::import("vinc");
            if (!py::isinstance<py::type>(type) ||
                !py::module_::import("builtins").attr("issubclass")(type, sdk.attr("BaseModule")).cast<bool>()) {
                throw py::type_error("Script must export class Module(vinc.BaseModule, mode=...)");
            }

            manual_ = type.attr("_vinc_mode").is(sdk.attr("RunMode").attr("Manual"));
            instance_ = type.attr("__new__")(type);
            instance_.attr("_vinc_context") = py::cast(state_);
            require_none(instance_.attr("__init__")());
            // Copy configuration while holding the GIL; native main never reads
            // Python attributes while its coordinator/worker threads are running.
            pump_options_ = instance_.attr("_vinc_pump_options").cast<PumpOptions>();
        });
    }

    Result<std::string> on_name(std::vector<std::string>& args) override {
        return invoke<std::string>(ErrorOperation::NameHook, [&] {
            // Existing central callers may include the ModuleType at argv[0].
            // The source strips that token before any Python hook is entered.
            py::list values = py::cast(args);
            auto name = instance_.attr("on_name")(values).cast<std::string>();
            args = values.cast<std::vector<std::string>>();
            return name;
        });
    }

    Result<void> on_start(const std::vector<std::string>& args) override {
        return invoke<void>(ErrorOperation::StartHook, [&] {
            require_none(instance_.attr("on_start")(args));
        });
    }

    Result<void> main() override {
        if (!manual_) {
            return context.pumpLoop(pump_options_);
        }

        return invoke<void>(ErrorOperation::MainHook, [&] {
            require_none(instance_.attr("main")());
        });
    }

    Result<void> on_stop() override {
        return invoke<void>(ErrorOperation::StopHook, [&] {
            require_none(instance_.attr("on_stop")());
        });
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        return invoke<CommandReply>(ErrorOperation::CommandHook, [&] {
            if (!args.empty() && args.front() == get_module_name()) {
                args.erase(args.begin());
            }

            auto result = instance_.attr("module_interface")(args);
            return read_command_reply(result);
        });
    }

    Result<std::vector<std::string>> module_autoComplete(std::vector<std::string> args) override {
        return invoke<std::vector<std::string>>(ErrorOperation::CompleteHook, [&] {
            if (!args.empty() && args.front() == get_module_name()) {
                args.erase(args.begin());
            }

            return instance_.attr("module_autoComplete")(args).cast<std::vector<std::string>>();
        });
    }
};

class PythonSource final : public detail::ModuleSource {
    py::object type_;
public:
    Result<void> prepare(const std::vector<std::string>& args, const detail::RuntimeServices&) override {
        py::gil_scoped_acquire gil;
        try {
            auto path = py::module_::import("pathlib").attr("Path")(args[detail::bootstrap::plugin_path]);
            py::module_::import("sys").attr("path").attr("insert")(1, path.attr("parent").attr("__str__")());
            auto util = py::module_::import("importlib.util");
            auto spec = util.attr("spec_from_file_location")("_vinc_application", path);
            auto script = util.attr("module_from_spec")(spec);
            py::module_::import("sys").attr("modules")["_vinc_application"] = script;
            spec.attr("loader").attr("exec_module")(script);
            type_ = script.attr("Module");
            return {};
        } catch (py::error_already_set& error) {
            return std::unexpected(report_exception(error, ErrorOperation::LoadPython,
                args[detail::bootstrap::module_type], std::stoull(args[detail::bootstrap::generation])));
        }
    }

    Result<detail::RuntimeModule> create() override {
        detail::RuntimeModule module(new PythonModule(), [](detail::ModuleObject* value) noexcept {
            delete static_cast<PythonModule*>(value);
        });
        auto initialized = static_cast<PythonModule*>(module.get())->initialize(type_);
        if (!initialized) {
            return std::unexpected(initialized.error());
        }

        return module;
    }

    bool fatal_command_errors() const noexcept override {
        return true;
    }

    void clear() noexcept override {
        py::gil_scoped_acquire gil;
        type_ = py::object{};
    }
};

void bind_errors(py::module_& module) {
    py::class_<NativeError>(module, "NativeError")
        .def_property_readonly("source", [](const NativeError& error) {
            return static_cast<std::uint32_t>(error.source);
        })
        .def_property_readonly("value", &NativeError::value);
    py::class_<ErrorRecord>(module, "ErrorRecord")
        .def_property_readonly("domain", [](const ErrorRecord& error) {
            return static_cast<std::uint32_t>(error.domain);
        })
        .def_readonly("code", &ErrorRecord::code)
        .def_readonly("operation", &ErrorRecord::operation)
        .def_readonly("native", &ErrorRecord::native);
    py::class_<Error>(module, "Error")
        .def_property_readonly("domain", [](const Error& error) {
            return static_cast<std::uint32_t>(error.domain);
        })
        .def_readonly("code", &Error::code)
        .def_readonly("operation", &Error::operation)
        .def_readonly("native", &Error::native)
        .def_property_readonly("causes", [](const Error& error) {
            return std::vector<ErrorRecord>(error.causes().begin(), error.causes().end());
        })
        .def_property_readonly("truncated", &Error::truncated);
    module.def("error_to_string", &error_to_string);
    module.def("format_utc", &format_utc, py::arg("unix_nanoseconds"));
}

struct HealthHandle {
    std::shared_ptr<ContextState> state;
};

void bind_health(py::module_& module) {
    py::enum_<Health>(module, "Health")
        .value("Unknown", Health::Unknown)
        .value("Healthy", Health::Healthy)
        .value("Degraded", Health::Degraded)
        .value("Unhealthy", Health::Unhealthy);
    py::class_<HealthHandle>(module, "HealthReporter")
        .def("report", [](const HealthHandle& handle, Health level, const py::str& reason) {
            ContextCall call(handle.state, ErrorOperation::ReportHealth);
            // Bound the UTF-8 conversion before requesting Python's cached bytes.
            // Native validation checks the actual byte count and embedded NULs.
            if (PyUnicode_GetLength(reason.ptr()) > static_cast<Py_ssize_t>(HealthReport::reason_capacity)) {
                raise_error(Error{ErrorCode::InvalidArgument, ErrorOperation::ReportHealth});
            }

            Py_ssize_t size = 0;
            const auto* bytes = PyUnicode_AsUTF8AndSize(reason.ptr(), &size);
            if (!bytes) {
                if (!PyErr_ExceptionMatches(PyExc_UnicodeEncodeError)) {
                    throw py::error_already_set();
                }

                PyErr_Clear();
                raise_error(Error{ErrorCode::InvalidArgument, ErrorOperation::ReportHealth});
            }

            const std::string_view text(bytes, static_cast<std::size_t>(size));
            unwrap(call.context().health.report(level, text));
        }, py::arg("level").noconvert(), py::arg("reason").noconvert() = py::str(""));
}

void bind_context(py::module_& module) {
    py::class_<PumpOptions>(module, "PumpOptions")
        .def(py::init([](std::uint32_t topic_workers) {
            return PumpOptions{topic_workers};
        }), py::arg("topic_workers") = 0)
        .def_readonly("topic_workers", &PumpOptions::topic_workers);
    py::class_<PumpStats>(module, "PumpStats")
        .def_readonly("callbacks", &PumpStats::callbacks)
        .def_readonly("commands", &PumpStats::commands)
        .def_readonly("lost_messages", &PumpStats::lost_messages)
        .def_readonly("stopped", &PumpStats::stopped);
    py::class_<ContextState, std::shared_ptr<ContextState>>(module, "Context")
        .def_property_readonly("health", [](std::shared_ptr<ContextState> state) {
            return HealthHandle{std::move(state)};
        })
        .def_property_readonly("commands", [](std::shared_ptr<ContextState> state) {
            return DescriptionHandle{std::move(state)};
        })
        .def("living", [](std::shared_ptr<ContextState> state) {
            ContextCall call(std::move(state));
            return call.context().living();
        })
        .def("get_mid", [](std::shared_ptr<ContextState> state) {
            ContextCall call(std::move(state));
            return call.module().get_mid();
        })
        .def("get_module_name", [](std::shared_ptr<ContextState> state) {
            ContextCall call(std::move(state));
            return call.module().get_module_name();
        })
        .def("pumpOnce", [](std::shared_ptr<ContextState> state) {
            ContextCall call(std::move(state));
            Result<PumpStats> result;
            {
                py::gil_scoped_release release;
                result = call.context().pumpOnce();
            }

            return unwrap(std::move(result));
        })
        .def("pumpLoop", [](std::shared_ptr<ContextState> state, PumpOptions options) {
            ContextCall call(std::move(state));
            Result<void> result;
            {
                py::gil_scoped_release release;
                result = call.context().pumpLoop(options);
            }

            unwrap(std::move(result));
        }, py::arg("options") = PumpOptions{})
        .def("waitForWork", [](std::shared_ptr<ContextState> state, std::optional<double> timeout) {
            ContextCall call(std::move(state), ErrorOperation::WaitForWork);
            auto deadline = Deadline::max();
            if (timeout) {
                const auto now = std::chrono::steady_clock::now();
                // Bound the conversion before duration_cast: floating-to-integral
                // overflow is not an acceptable way to reject external input.
                const auto maximum_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                    Deadline::max() - now).count();
                if (!std::isfinite(*timeout) || *timeout < 0 || *timeout > maximum_seconds) {
                    raise_error(Error{ErrorCode::InvalidArgument, ErrorOperation::WaitForWork});
                }

                deadline = now + std::chrono::duration_cast<Deadline::duration>(
                    std::chrono::duration<double>{*timeout});
            }

            Result<void> result;
            {
                py::gil_scoped_release release;
                result = call.context().waitForWork(deadline);
            }

            unwrap(std::move(result));
        }, py::arg("timeout") = py::none());
}
}

PYBIND11_MODULE(_native, module) {
    using namespace vinc::python;
    bind_errors(module);
    bind_health(module);
    bind_commands(module);
    bind_context(module);
    bind_services(module);
    bind_messages(module);
    bind_rpc(module);
    module.def("_run", [](std::vector<std::string> args) {
        // A process has exactly one admission/lifetime; never reconnect with a
        // different MID or reuse wrappers after the first runtime has retired.
        static std::atomic_flag started = ATOMIC_FLAG_INIT;
        if (started.test_and_set()) {
            throw py::value_error("VINC runtime already used in this process");
        }

        if (args.size() > vinc::detail::bootstrap::argument_count &&
            args[vinc::detail::bootstrap::argument_count] == args[vinc::detail::bootstrap::module_type]) {
            args.erase(args.begin() + vinc::detail::bootstrap::argument_count);
        }

        PythonSource source;
        py::gil_scoped_release release;
        return vinc::detail::run_module_runtime(args, source);
    });
}
