#pragma once
#include <vinc/message/detail/framework_access.hpp>
#include <vinc/message_bus/detail/dispatch.hpp>
#include <vinc/python/detail/message_view.hpp>

namespace vinc::python {
// One GIL-protected scope per invocation. Child views keep only their index
// and this scope, never a mapping, a Reader token or a writable Binding.
struct ReadScope {
    storage::Access root;

    void check() const {
        if (!root.image || !storage::FrameworkAccess::readable(root)) {
            expired_message();
        }
    }
};

template<class T> struct ReadView {
    std::shared_ptr<const ReadScope> scope;
    std::uint64_t id;

    storage::Access checked() const {
        scope->check();
        auto field = scope->root;
        field.id = id;
        return field;
    }

    View<T> copy() const {
        const auto access = checked();
        storage::Type type;
        if constexpr (storage::Record<T>) {
            type = storage::record_type<T>();
        } else {
            type = storage::type<typename storage::IsArray<T>::Element>();
        }
        auto binding = unwrap(storage::copy_image_record(access.image, id, type));
        return {{std::move(binding), std::make_shared<PayloadOwner>()}};
    }
};

template<class T> struct PythonReadLoan : ReadScope {
    const message_bus::ReadLoan<T>* message;

    explicit PythonReadLoan(const message_bus::ReadLoan<T>& loan)
        : ReadScope{message_bus::detail::DispatchAccess::access(loan)}, message(&loan) {
    }

    const message_bus::ReadLoan<T>& checked() const {
        check();
        return *message;
    }

    static py::object deliver(const py::object& callback, const message_bus::ReadLoan<T>& loan) {
        auto view = std::make_shared<PythonReadLoan>(loan);
        // Formatting a Python exception can call user code again. Invalidate
        // every Python view under the GIL and release the native pin first.
        struct Revoke {
            PythonReadLoan& view;
            ~Revoke() {
                const auto& loan = *view.message;
                view.message = nullptr;
                view.root = {};
                message_bus::detail::DispatchAccess::finish(loan);
            }
        } revoke{*view};
        return callback(view);
    }
};

template<class T> py::object read_child(const std::shared_ptr<const ReadScope>& scope,
                                        const storage::Access& child) {
    if constexpr (storage::scalar<T>) {
        return py::cast(storage::decode<T>(storage::access_read(child, 0)));
    } else {
        return py::cast(ReadView<T>{scope, child.id});
    }
}

template<class T> void bind_read_view(py::module_& module);

template<class T> struct ReadFieldVisitor {
    py::module_& module;
    py::class_<ReadView<T>>& type;

    template<class Field> void field(const char* name, std::uint64_t index) {
        using Value = typename FieldValue<Field>::Type;
        if constexpr (!storage::scalar<Value>) {
            bind_read_view<Value>(module);
        }
        type.def_property_readonly(name, [index](const ReadView<T>& view) {
            return read_child<Value>(view.scope, storage::access_child(view.checked(), index));
        });
    }
};

template<class T> void bind_read_view(py::module_& module) {
    const auto name = "_Read_" + view_name<T>();
    if (py::hasattr(module, name.c_str())) {
        return;
    }

    auto type = py::class_<ReadView<T>>(module, name.c_str());
    type.def("__copy__", &ReadView<T>::copy);
    if constexpr (storage::Record<T>) {
        T::ribosome_visit_fields(ReadFieldVisitor<T>{module, type});
    } else {
        using Element = typename storage::IsArray<T>::Element;
        if constexpr (!storage::scalar<Element>) {
            bind_read_view<Element>(module);
        }
        auto item = [](const ReadView<T>& view, py::handle key) {
            const auto access = view.checked();
            const auto index = index_value(key, storage::access_size(access));
            if constexpr (storage::scalar<Element>) {
                return py::cast(storage::decode<Element>(storage::access_read(access, index)));
            } else {
                return read_child<Element>(view.scope, storage::access_child(access, index));
            }
        };
        type.def("__len__", [](const ReadView<T>& view) {
            return storage::access_size(view.checked());
        });
        type.def_property_readonly("capacity", [](const ReadView<T>& view) {
            const auto access = view.checked();
            return storage::image_capacity(access.image, access.id);
        });
        type.def("__getitem__", item);
        type.def("copy", &ReadView<T>::copy);
        type.def("at", [item](const ReadView<T>& view, py::handle key) {
            auto value = item(view, key);
            if constexpr (storage::scalar<Element>) {
                return value;
            } else {
                return py::cast(py::cast<ReadView<Element>>(value).copy());
            }
        });
        if constexpr (std::is_same_v<T, message::MessageString>) {
            type.def("to_bytes", [](const ReadView<T>& view) {
                const auto access = view.checked();
                const auto count = storage::access_size(access);
                std::string bytes(static_cast<std::size_t>(count), '\0');
                for (std::uint64_t index = 0; index < count; ++index) {
                    const auto value = storage::access_read(access, index);
                    bytes[static_cast<std::size_t>(index)] = static_cast<char>(storage::decode<std::uint8_t>(value));
                }
                return py::bytes(bytes);
            });
            type.def("decode", [](py::object self) {
                return self.attr("to_bytes")().attr("decode")("utf-8", "strict");
            });
        }
    }
}
}
