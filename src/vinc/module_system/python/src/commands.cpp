#include <vinc/python/detail/bridge.hpp>
#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/error.hpp>
#include <cmath>
#include <optional>
#include <utility>

namespace vinc::python {
namespace {
std::optional<std::int32_t> read_code(py::handle value) {
    if (!PyLong_Check(value.ptr()) || PyBool_Check(value.ptr())) {
        return {};
    }

    int overflow = 0;
    const auto code = PyLong_AsLongLongAndOverflow(value.ptr(), &overflow);
    if (overflow || !std::in_range<std::int32_t>(code)) {
        return {};
    }

    return static_cast<std::int32_t>(code);
}

struct Conversion {
    std::size_t bytes;
    std::size_t nodes;

    std::optional<std::string> string(PyObject* object) {
        if (!PyUnicode_Check(object) || PyUnicode_GetLength(object) > static_cast<Py_ssize_t>(bytes)) {
            return {};
        }

        Py_ssize_t size = 0;
        auto text = PyUnicode_AsUTF8AndSize(object, &size);
        if (!text) {
            PyErr_Clear();
            return {};
        }

        if (size < 0 || static_cast<std::size_t>(size) > bytes) {
            return {};
        }

        bytes -= static_cast<std::size_t>(size);
        return std::string(text, static_cast<std::size_t>(size));
    }

    std::optional<CommandValue> read(PyObject* object, std::size_t depth) {
        // Check before descending, including on repeated references. Cyclic
        // containers exhaust this bound without recursive Python conversion.
        if (depth == 0 || nodes == 0) {
            return {};
        }

        --nodes;
        if (object == Py_None) {
            return CommandValue{};
        }
        if (PyBool_Check(object)) {
            return CommandValue{object == Py_True};
        }
        if (PyLong_Check(object)) {
            int overflow = 0;
            const auto number = PyLong_AsLongLongAndOverflow(object, &overflow);
            if (!overflow) {
                return CommandValue{number};
            }

            if (overflow > 0) {
                const auto large = PyLong_AsUnsignedLongLong(object);
                if (!PyErr_Occurred()) {
                    return CommandValue{large};
                }

                PyErr_Clear();
            }

            return {};
        }
        if (PyFloat_Check(object)) {
            auto number = PyFloat_AsDouble(object);
            if (!std::isfinite(number)) {
                return {};
            }

            return CommandValue{number};
        }
        if (PyUnicode_Check(object)) {
            auto text = string(object);
            if (!text) {
                return {};
            }

            return CommandValue{std::move(*text)};
        }
        if (PyList_Check(object)) {
            CommandArray array;
            const auto count = PyList_Size(object);
            if (count > static_cast<Py_ssize_t>(nodes)) {
                return {};
            }

            for (Py_ssize_t index = 0; index < count; ++index) {
                auto item = read(PyList_GetItem(object, index), depth - 1);
                if (!item) {
                    return {};
                }

                array.push_back(std::move(*item));
            }

            return CommandValue{std::move(array)};
        }
        if (PyDict_Check(object)) {
            CommandObject fields;
            PyObject* key = nullptr;
            PyObject* value = nullptr;
            Py_ssize_t position = 0;
            while (PyDict_Next(object, &position, &key, &value)) {
                auto name = string(key);
                auto item = read(value, depth - 1);
                if (!name || !item || !fields.emplace(std::move(*name), std::move(*item)).second) {
                    return {};
                }
            }

            return CommandValue{std::move(fields)};
        }

        return {};
    }
};
}

Result<CommandReply> read_command_reply(const py::object& result) {
    const auto invalid = std::unexpected(Error{ErrorCode::ReplyOutcomeUnknown, ErrorOperation::CommandHook});
    if (PyLong_Check(result.ptr())) {
        auto code = read_code(result);
        if (!code) {
            return invalid;
        }

        return CommandReply{*code};
    }

    CommandReply reply;
    py::handle data = result;
    if (PyTuple_Check(result.ptr())) {
        auto reply_type = py::module_::import("vinc").attr("CommandReply");
        if (py::type::of(result).ptr() != reply_type.ptr() || PyTuple_Size(result.ptr()) != 2) {
            return invalid;
        }

        auto code = read_code(PyTuple_GetItem(result.ptr(), 0));
        if (!code) {
            return invalid;
        }

        reply.return_code = *code;
        data = PyTuple_GetItem(result.ptr(), 1);
        if (data.is_none()) {
            return reply;
        }
    }

    if (!PyDict_Check(data.ptr())) {
        return invalid;
    }

    Conversion conversion{detail::reply_data_limit, detail::reply_node_limit};
    auto parsed = conversion.read(data.ptr(), detail::reply_depth_limit);
    if (!parsed) {
        return invalid;
    }

    reply.data = std::get<CommandObject>(std::move(parsed->value));
    return reply;
}

void bind_commands(py::module_& module) {
    // Keep the wrapper in Python's GC graph. An invalid dict can refer back
    // to its own reply and must remain collectible even after conversion fails.
    module.attr("CommandReply") = py::module_::import("collections").attr("namedtuple")(
        "CommandReply", "return_code data", py::arg("defaults") = py::make_tuple(0, py::none()),
        py::arg("module") = "vinc");

    py::class_<DescriptionHandle>(module, "CommandDescriptions")
        .def("describe", [](const DescriptionHandle& handle, py::list path, py::str description, py::list arguments) {
            constexpr std::size_t catalog_nodes = 1024;
            Conversion conversion{detail::catalog_limit, catalog_nodes};
            auto text = conversion.string(description.ptr());
            if (!text || path.size() > catalog_nodes) {
                throw py::value_error("invalid or oversized command description");
            }

            std::vector<std::string> tokens;
            for (auto word : path) {
                auto token = conversion.string(word.ptr());
                if (!token) {
                    throw py::value_error("command path must contain UTF-8 strings");
                }

                tokens.push_back(std::move(*token));
            }

            auto fields = conversion.read(arguments.ptr(), detail::reply_depth_limit);
            if (!fields) {
                throw py::value_error("invalid or oversized command arguments");
            }

            ContextCall call(handle.state, ErrorOperation::Command);
            unwrap(call.context().commands.describe(std::move(tokens), std::move(*text),
                                                    std::get<CommandArray>(std::move(fields->value))));
        }, py::arg("path").noconvert(), py::arg("description").noconvert(),
           py::arg("arguments").noconvert() = py::list())
        .def("set_complete", [](const DescriptionHandle& handle, bool complete) {
            ContextCall call(handle.state, ErrorOperation::Command);
            unwrap(call.context().commands.set_complete(complete));
        }, py::arg("complete").noconvert() = true);
}
}
