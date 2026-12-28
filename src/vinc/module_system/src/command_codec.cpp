#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/error.hpp>
#include <vinc/osal/detail/utf8.hpp>
#include <bit>
#include <cmath>
#include <set>

namespace vinc {
namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;
using control::Bytes;

Error invalid(ErrorCode code = ErrorCode::InvalidArgument) {
    return Error{code, ErrorOperation::Command};
}

// Wire tags are explicit. Never send variant indices, sizeof(size_t), or native layout.
constexpr std::uint32_t wire_version = 1;
constexpr std::size_t reply_prefix = 12;
constexpr std::size_t catalog_nodes = 1024;
enum class Tag : std::uint32_t {
    Null = 0, False = 1, True = 2, Signed = 3, Unsigned = 4,
    Number = 5, Text = 6, Array = 7, Object = 8
};

struct Encoder {
    Bytes bytes;
    std::size_t limit;
    std::size_t nodes;

    Result<void> text(std::string_view value) {
        if (value.size() > limit || bytes.size() + 4 + value.size() > limit) {
            return std::unexpected(invalid(ErrorCode::CapacityExceeded));
        }

        if (!osal::detail::valid_utf8_encoding(value)) {
            return std::unexpected(invalid());
        }

        if (auto result = control::put_string(bytes, value); !result) {
            return std::unexpected(wrap_error(ErrorCode::CapacityExceeded, ErrorOperation::Command,
                                              result.error()));
        }

        return {};
    }

    template<class Container>
    Result<void> collection(const Container& items, std::size_t depth) {
        if (items.size() > nodes || (!items.empty() && depth <= 1)) {
            return std::unexpected(invalid(ErrorCode::CapacityExceeded));
        }

        control::put_u32(bytes, static_cast<std::uint32_t>(items.size()));
        for (const auto& item : items) {
            if constexpr (std::same_as<Container, CommandObject>) {
                if (auto result = text(item.first); !result) {
                    return result;
                }

                if (auto result = write(item.second, depth - 1); !result) {
                    return result;
                }
            } else if (auto result = write(item, depth - 1); !result) {
                return result;
            }
        }

        return {};
    }

    void tag(Tag type) {
        control::put_u32(bytes, static_cast<std::uint32_t>(type));
    }

    Result<void> write(const CommandValue& item, std::size_t depth) {
        if (nodes == 0 || depth == 0 || bytes.size() >= limit) {
            return std::unexpected(invalid(ErrorCode::CapacityExceeded));
        }

        --nodes;
        const auto& value = item.value;
        if (std::holds_alternative<std::nullptr_t>(value)) {
            tag(Tag::Null);
        } else if (auto flag = std::get_if<bool>(&value)) {
            tag(*flag ? Tag::True : Tag::False);
        } else if (auto integer = std::get_if<std::int64_t>(&value)) {
            tag(Tag::Signed);
            control::put_u64(bytes, std::bit_cast<std::uint64_t>(*integer));
        } else if (auto natural = std::get_if<std::uint64_t>(&value)) {
            tag(Tag::Unsigned);
            control::put_u64(bytes, *natural);
        } else if (auto number = std::get_if<double>(&value)) {
            if (!std::isfinite(*number)) {
                return std::unexpected(invalid());
            }

            tag(Tag::Number);
            control::put_u64(bytes, std::bit_cast<std::uint64_t>(*number));
        } else if (auto string = std::get_if<std::string>(&value)) {
            tag(Tag::Text);
            return text(*string);
        } else if (auto array = std::get_if<CommandArray>(&value)) {
            tag(Tag::Array);
            return collection(*array, depth);
        } else if (auto object = std::get_if<CommandObject>(&value)) {
            tag(Tag::Object);
            return collection(*object, depth);
        } else {
            return std::unexpected(invalid());
        }

        return {};
    }
};

struct Decoder {
    control::Reader reader;
    std::size_t nodes;

    template<class Container>
    Result<Container> collection(std::size_t depth) {
        const auto count = reader.u32();
        if (count > nodes || (count > 0 && depth <= 1)) {
            return std::unexpected(invalid(ErrorCode::Protocol));
        }

        Container items;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::string key;
            if constexpr (std::same_as<Container, CommandObject>) {
                key = reader.string();
                if (!osal::detail::valid_utf8_encoding(key) || items.contains(key)) {
                    return std::unexpected(invalid(ErrorCode::Protocol));
                }
            }

            auto item = read(depth - 1);
            if (!item) {
                return std::unexpected(item.error());
            }

            if constexpr (std::same_as<Container, CommandObject>) {
                items.emplace(std::move(key), std::move(*item));
            } else {
                items.push_back(std::move(*item));
            }
        }

        return items;
    }

    Result<CommandValue> read(std::size_t depth) {
        if (nodes == 0 || depth == 0) {
            return std::unexpected(invalid(ErrorCode::Protocol));
        }

        --nodes;
        switch (static_cast<Tag>(reader.u32())) {
        case Tag::Null:
            return nullptr;
        case Tag::False:
            return false;
        case Tag::True:
            return true;
        case Tag::Signed:
            return std::bit_cast<std::int64_t>(reader.u64());
        case Tag::Unsigned:
            return reader.u64();
        case Tag::Number: {
            auto number = std::bit_cast<double>(reader.u64());
            if (std::isfinite(number)) {
                return number;
            }
            break;
        }
        case Tag::Text: {
            auto text = reader.string();
            if (osal::detail::valid_utf8_encoding(text)) {
                return CommandValue{std::move(text)};
            }
            break;
        }
        case Tag::Array:
            return collection<CommandArray>(depth);
        case Tag::Object:
            return collection<CommandObject>(depth);
        }

        return std::unexpected(invalid(ErrorCode::Protocol));
    }
};

template<class T>
const T* field(const CommandObject& fields, std::string_view name) {
    auto item = fields.find(name);
    if (item == fields.end()) {
        return nullptr;
    }

    return std::get_if<T>(&item->second.value);
}

bool valid_token(const std::string* token) {
    return token && !token->empty() && token->find('\0') == std::string::npos;
}

bool valid_argument(const CommandObject& fields) {
    if (!valid_token(field<std::string>(fields, "type")) || !field<bool>(fields, "required")) {
        return false;
    }

    for (const auto& [key, item] : fields) {
        if (key == "minimum" || key == "maximum") {
            if (!std::holds_alternative<std::int64_t>(item.value)
                && !std::holds_alternative<std::uint64_t>(item.value)
                && !std::holds_alternative<double>(item.value)) {
                return false;
            }
        } else if (key == "choices") {
            if (!std::holds_alternative<CommandArray>(item.value)) {
                return false;
            }
        } else if (key == "description" || key == "unit") {
            if (!std::holds_alternative<std::string>(item.value)) {
                return false;
            }
        } else if (key != "type" && key != "required" && key != "default" && key != "name") {
            return false;
        }
    }

    return true;
}

bool valid_descriptions(const CommandArray& commands) {
    std::set<std::vector<std::string_view>> paths;
    for (auto& command : commands) {
        auto object = std::get_if<CommandObject>(&command.value);
        if (!object || object->size() != 3 || !valid_token(field<std::string>(*object, "description"))) {
            return false;
        }

        auto path = field<CommandArray>(*object, "path");
        auto arguments = field<CommandArray>(*object, "arguments");
        if (!path || path->empty() || !arguments) {
            return false;
        }

        std::vector<std::string_view> key;
        for (auto& word : *path) {
            auto token = std::get_if<std::string>(&word.value);
            if (!valid_token(token)) {
                return false;
            }

            key.emplace_back(*token);
        }

        if (!paths.insert(std::move(key)).second) {
            return false;
        }

        std::set<std::string_view> names;
        for (auto& argument : *arguments) {
            auto fields = std::get_if<CommandObject>(&argument.value);
            if (!fields || !valid_argument(*fields)) {
                return false;
            }

            auto name = field<std::string>(*fields, "name");
            if (!valid_token(name) || !names.insert(*name).second) {
                return false;
            }
        }
    }

    return true;
}
}

namespace detail {
Result<Bytes> encode_command_object(const CommandObject& object, std::size_t limit,
                                   std::size_t depth, std::size_t nodes) {
    if (nodes == 0 || depth == 0 || limit > control::max_payload) {
        return std::unexpected(invalid(ErrorCode::CapacityExceeded));
    }

    Encoder writer{{}, limit, nodes - 1};
    control::put_u32(writer.bytes, wire_version);
    if (auto result = writer.collection(object, depth); !result) {
        return std::unexpected(result.error());
    }

    if (writer.bytes.size() > limit) {
        return std::unexpected(invalid(ErrorCode::CapacityExceeded));
    }

    return std::move(writer.bytes);
}

Result<CommandObject> decode_command_object(std::span<const std::byte> bytes, std::size_t limit,
                                           std::size_t depth, std::size_t nodes) {
    if (nodes == 0 || depth == 0 || bytes.size() > limit || bytes.size() > control::max_payload) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    Decoder decoder{control::Reader{bytes}, nodes - 1};
    if (decoder.reader.u32() != wire_version) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    auto result = decoder.collection<CommandObject>(depth);
    if (!result || !decoder.reader.done()) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    return result;
}

Result<Bytes> encode_command_reply(const CommandReply& reply) {
    Bytes bytes;
    control::put_u32(bytes, wire_version);
    control::put_u32(bytes, std::bit_cast<std::uint32_t>(reply.return_code));
    // Distinguish an absent object from a complete loss of its bytes.
    control::put_u32(bytes, reply.data ? 1 : 0);
    if (reply.data) {
        auto data = encode_command_object(*reply.data);
        if (!data) {
            return std::unexpected(data.error());
        }

        bytes.insert(bytes.end(), data->begin(), data->end());
    }

    return bytes;
}

Result<CommandReply> decode_command_reply(std::span<const std::byte> bytes) {
    if (bytes.size() < reply_prefix) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    control::Reader reader(bytes.first(reply_prefix));
    const auto version = reader.u32();
    CommandReply reply{std::bit_cast<std::int32_t>(reader.u32())};
    const auto present = reader.u32();
    if (!reader.done() || version != wire_version || present > 1 ||
        (present == 0 && bytes.size() != reply_prefix)) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    if (present) {
        auto data = decode_command_object(bytes.subspan(reply_prefix));
        if (!data) {
            return std::unexpected(data.error());
        }

        reply.data = std::move(*data);
    }

    return reply;
}

Result<Bytes> encode_ready(std::string_view name, CommandCatalog catalog) {
    CommandObject envelope;
    envelope.emplace("name", name);
    envelope.emplace("complete", catalog.complete);
    envelope.emplace("commands", std::move(catalog.commands));
    return encode_command_object(envelope, catalog_limit + name.size(), reply_depth_limit, catalog_nodes);
}

Result<CommandCatalog> decode_ready(std::span<const std::byte> bytes, std::string_view expected_name) {
    auto envelope = decode_command_object(bytes, catalog_limit + expected_name.size(), reply_depth_limit, catalog_nodes);
    if (!envelope || envelope->size() != 3) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    auto name = field<std::string>(*envelope, "name");
    auto complete = field<bool>(*envelope, "complete");
    auto items = envelope->find("commands");
    if (!name || *name != expected_name || !complete || items == envelope->end()) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    auto commands = std::get_if<CommandArray>(&items->second.value);
    if (!commands || (*complete && commands->empty()) || !valid_descriptions(*commands)) {
        return std::unexpected(invalid(ErrorCode::Protocol));
    }

    return CommandCatalog{std::move(*commands), *complete};
}
}

Result<void> CommandDescriptions::describe(std::vector<std::string> path, std::string description,
                                          CommandArray arguments) {
    if (path.size() > catalog_nodes) {
        return std::unexpected(invalid(ErrorCode::CapacityExceeded));
    }

    CommandArray tokens;
    for (auto& token : path) {
        tokens.emplace_back(std::move(token));
    }

    CommandObject entry;
    entry.emplace("path", std::move(tokens));
    entry.emplace("description", std::move(description));
    entry.emplace("arguments", std::move(arguments));
    // Validate before copying untrusted sizes or recursively inspecting user data.
    auto checked = detail::encode_command_object(entry, detail::catalog_limit,
                                                  detail::reply_depth_limit, catalog_nodes);
    if (!checked) {
        return std::unexpected(checked.error());
    }

    std::lock_guard lock(mutex_);
    if (sealed_) {
        return std::unexpected(invalid());
    }

    auto candidate = catalog_;
    candidate.commands.emplace_back(std::move(entry));
    if (!valid_descriptions(candidate.commands)) {
        return std::unexpected(invalid());
    }

    // Count the enclosing nodes too, so registration can never exceed Ready's budget.
    auto envelope = detail::encode_ready({}, candidate);
    if (!envelope) {
        return std::unexpected(envelope.error());
    }

    catalog_ = std::move(candidate);
    return {};
}

Result<void> CommandDescriptions::set_complete(bool complete) {
    std::lock_guard lock(mutex_);
    if (sealed_ || (complete && catalog_.commands.empty())) {
        return std::unexpected(invalid());
    }

    catalog_.complete = complete;
    return {};
}

CommandCatalog CommandDescriptions::seal() {
    std::lock_guard lock(mutex_);
    sealed_ = true;
    return std::move(catalog_);
}
}
