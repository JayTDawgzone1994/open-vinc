#include <vinc/control_api/detail/protocol.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>

namespace vinc::control_api::detail {
namespace {
using Json = nlohmann::json;
constexpr std::int64_t safe_limit = 9007199254740991LL;

// Build an owning command tree directly from SAX events. Checking limits
// before pushing a container avoids recursion on adversarial nesting. Key
// equality is checked *after* unescaping, before insertion can lose a value.
class Parser final : public nlohmann::json_sax<Json> {
    struct Frame {
        CommandValue container;
        std::string key;
    };
    std::vector<Frame> frames_;
    std::size_t nodes_ = 0;

    bool count() {
        if (frames_.size() >= depth_limit || ++nodes_ > node_limit) {
            rejection = reject(-32011, "capacity_exceeded");
            return false;
        }

        return true;
    }

    bool append(CommandValue value) {
        if (frames_.empty()) {
            root = std::move(value);
        } else {
            auto& parent = frames_.back();
            if (auto* array = std::get_if<CommandArray>(&parent.container.value)) {
                array->push_back(std::move(value));
            } else {
                auto& map = std::get<CommandObject>(parent.container.value);
                map.emplace(std::move(parent.key), std::move(value));
            }
        }

        return true;
    }

    bool begin(CommandValue container) {
        if (!count()) {
            return false;
        }

        frames_.push_back({std::move(container), {}});
        return true;
    }

    bool end() {
        auto value = std::move(frames_.back().container);
        frames_.pop_back();
        return append(std::move(value));
    }

public:
    CommandObject rejection;
    CommandValue root;

    bool null() override {
        return count() && append(nullptr);
    }
    bool boolean(bool value) override {
        return count() && append(value);
    }
    bool number_integer(number_integer_t value) override {
        return count() && append(value);
    }
    bool number_unsigned(number_unsigned_t value) override {
        return count() && append(value);
    }
    bool number_float(number_float_t value, const string_t& token) override {
        // The JSON library promotes integer overflow to a double. Reject
        // that promotion instead of silently delivering a rounded integer.
        if (!std::isfinite(value) || token.find_first_of(".eE") == std::string::npos) {
            rejection = reject(-32600, "invalid_request");
            return false;
        }

        return count() && append(value);
    }
    bool string(string_t& value) override {
        return count() && append(std::move(value));
    }
    bool binary(binary_t&) override {
        return false;
    }
    bool start_object(std::size_t) override {
        return begin(CommandObject{});
    }
    bool key(string_t& key) override {
        auto& frame = frames_.back();
        if (std::get<CommandObject>(frame.container.value).contains(key)) {
            rejection = reject(-32600, "invalid_request");
            return false;
        }

        frame.key = std::move(key);
        return true;
    }
    bool end_object() override {
        return end();
    }
    bool start_array(std::size_t) override {
        return begin(CommandArray{});
    }
    bool end_array() override {
        return end();
    }
    bool parse_error(std::size_t, const std::string&, const Json::exception&) override {
        return false;
    }
};

std::string encode_id(const CommandValue& id) {
    if (const auto* text = std::get_if<std::string>(&id.value)) {
        return Json(*text).dump();
    }
    if (const auto* value = std::get_if<std::uint64_t>(&id.value); value && *value <= safe_limit) {
        return std::to_string(*value);
    }
    if (const auto* value = std::get_if<std::int64_t>(&id.value);
        value && *value >= -safe_limit && *value <= safe_limit) {
        return std::to_string(*value);
    }

    return {};
}

Json encode(const CommandValue& value) {
    return std::visit([](const auto& field) -> Json {
        using T = std::decay_t<decltype(field)>;
        if constexpr (std::same_as<T, CommandObject>) {
            Json object = Json::object();
            for (const auto& [name, item] : field) {
                object[name] = encode(item);
            }
            return object;
        } else if constexpr (std::same_as<T, CommandArray>) {
            Json array = Json::array();
            for (const auto& item : field) {
                array.push_back(encode(item));
            }
            return array;
        } else if constexpr (std::integral<T> && !std::same_as<T, bool>) {
            if (!std::in_range<std::int64_t>(field) || static_cast<std::int64_t>(field) > safe_limit ||
                static_cast<std::int64_t>(field) < -safe_limit) {
                return std::to_string(field);
            }

            return field;
        } else {
            return field;
        }
    }, value.value);
}
}

CommandObject reject(int code, std::string_view reason) {
    CommandObject data{{"reason", reason}, {"retryable", code == -32009}};
    CommandObject failure{{"code", code}, {"message", reason}, {"data", std::move(data)}};
    return {{"error", std::move(failure)}};
}

std::optional<Request> parse(std::string_view line) {
    Request request;
    request.id = "null";
    Parser parser;
    if (line.size() > request_bytes) {
        request.rejection = reject(-32011, "capacity_exceeded");
        return request;
    }
    if (line.contains('\0') || !Json::sax_parse(line, &parser)) {
        request.rejection = parser.rejection.empty() ? reject(-32700, "parse_error") : std::move(parser.rejection);
        return request;
    }

    auto* object = std::get_if<CommandObject>(&parser.root.value);
    if (!object) {
        request.rejection = reject(-32600, "invalid_request");
        return request;
    }
    if (!object->contains("id")) {
        return std::nullopt;
    }

    auto id = encode_id(object->at("id"));
    if (id.empty()) {
        request.rejection = reject(-32600, "invalid_request");
        return request;
    }

    request.id = std::move(id);
    const bool has_params = object->contains("params");
    if (object->size() != (has_params ? 4u : 3u) || !object->contains("jsonrpc") ||
        object->at("jsonrpc") != CommandValue("2.0") || !object->contains("method")) {
        request.rejection = reject(-32600, "invalid_request");
        return request;
    }

    auto* method = std::get_if<std::string>(&object->at("method").value);
    if (!method || method->empty()) {
        request.rejection = reject(-32600, "invalid_request");
        return request;
    }

    request.method = std::move(*method);
    if (has_params) {
        auto* params = std::get_if<CommandObject>(&object->at("params").value);
        if (!params) {
            request.rejection = reject(-32602, "invalid_params");
            return request;
        }

        request.params = std::move(*params);
    }

    return request;
}

std::string serialize(const CommandObject& object) {
    Json json = Json::object();
    for (const auto& [key, value] : object) {
        json[key] = encode(value);
    }

    // Management codec validates UTF-8 and finite values. This final
    // conversion must still not unwind through the listener on bad text.
    try {
        return json.dump();
    } catch (const Json::type_error&) {
        return {};
    }
}

std::string respond(std::string_view id, const CommandObject& body) {
    std::string envelope = R"({"jsonrpc":"2.0","id":)";
    envelope.append(id);
    envelope += ',';
    auto fields = serialize(body);
    // An operation could have already been accepted. Tell clients to resolve
    // its ID and never suggest that blind resubmission is safe.
    if (fields.empty() || envelope.size() + fields.size() - 1 > response_bytes) {
        fields = serialize(reject(-32603, "internal_error"));
    }

    envelope.append(fields, 1);
    envelope += '\n';
    return envelope;
}
}
