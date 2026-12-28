#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/error.hpp>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace vinc;

static_assert(std::is_convertible_v<std::int32_t, Result<CommandReply>>);
static_assert(!std::is_convertible_v<bool, Result<CommandReply>>);
static_assert(!std::is_convertible_v<std::uint64_t, Result<CommandReply>>);

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class T>
T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error("unexpected command codec error " + std::to_string(result.error().code));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

void replies() {
    const CommandObject data{
        {"arr", CommandArray{nullptr, true, false, -0.125, "中文", CommandObject{{"count", 3}}}},
        {"low", INT64_MIN}, {"high", UINT64_MAX}, {"zero", std::string("A\0B", 3)}
    };
    auto bytes = take(detail::encode_command_reply(CommandReply{-37, data}));
    auto decoded = take(detail::decode_command_reply(bytes));
    check(decoded.return_code == -37 && decoded.data == data, "lossless model and signed status");
    for (std::size_t end = 0; end < bytes.size(); ++end) {
        check(!detail::decode_command_reply(std::span(bytes).first(end)), "accepted truncated reply");
    }

    bytes.push_back(std::byte{});
    check(!detail::decode_command_reply(bytes), "accepted trailing data");
    auto empty = take(detail::decode_command_reply(take(detail::encode_command_reply(CommandReply::success({})))));
    check(empty.data && empty.data->empty(), "empty object became null");
    auto status = take(detail::decode_command_reply(take(detail::encode_command_reply(-1))));
    check(status.return_code == -1 && !status.data, "integer-only reply unexpectedly has data");
}

void invalid_values() {
    check(!detail::encode_command_object({{"bad", std::numeric_limits<double>::infinity()}}), "non-finite");
    check(!detail::encode_command_object({{"bad", "\xff"}}), "invalid text");
    check(!detail::encode_command_object({{"\xed\xa0\x80", 1}}), "invalid key");
    check(!detail::encode_command_object({{"big", std::string(detail::reply_data_limit, 'x')}}), "size");
    CommandObject full{{"items", CommandArray(detail::reply_node_limit - 2)}};
    auto encoded = take(detail::encode_command_object(full));
    check(take(detail::decode_command_object(encoded)) == full, "valid node boundary");
    full.emplace("extra", 1);
    check(!detail::encode_command_object(full), "node overflow");

    CommandObject deep;
    for (std::size_t i = 1; i < detail::reply_depth_limit; ++i) {
        CommandObject next;
        next.emplace("child", std::move(deep));
        deep = std::move(next);
    }

    auto valid = take(detail::encode_command_object(deep));
    check(take(detail::decode_command_object(valid)) == deep, "valid depth boundary");
    check(!detail::encode_command_object({{"extra", deep}}), "depth overflow");
    check(!detail::decode_command_object(valid, valid.size() - 1), "oversized input");

    // Keys of equal length allow a valid object to be corrupted without truncation.
    auto duplicate = take(detail::encode_command_object({{"a", nullptr}, {"b", nullptr}}));
    duplicate[duplicate.size() - 5] = std::byte{'a'};
    check(!detail::decode_command_object(duplicate), "duplicate key");
}

void catalog() {
    CommandDescriptions registry;
    check(!registry.describe({}, "empty path"), "empty path accepted");
    check(!registry.describe({"unknown"}, "", {}), "empty description accepted");
    check(!registry.describe({"foo"}, "missing required", {CommandObject{{"name", "x"}, {"type", "int"}}}),
          "invalid argument accepted");
    const CommandObject argument{{"name", "duration"}, {"required", true}, {"type", "uint32"},
                                 {"unit", "ms"}, {"minimum", 1}, {"maximum", 500}};
    check(!registry.describe({"foo"}, "duplicate", {argument, argument}), "duplicate argument accepted");
    check(!registry.describe({"foo"}, std::string(detail::catalog_limit, 'x')), "catalog overflow");
    take(registry.describe({"foo"}, "Run", {argument}));
    check(!registry.describe({"foo"}, "duplicate"), "duplicate path accepted");
    take(registry.describe({"a b", "c"}, "Path A"));
    take(registry.describe({"a", "b c"}, "Path B"));
    take(registry.set_complete());

    auto encoded = take(detail::encode_ready("node", {}));
    auto decoded = take(detail::decode_ready(encoded, "node"));
    check(!decoded.complete && decoded.commands.empty(), "default must be partial");
    check(!detail::decode_ready(encoded, "other"), "wrong approved name");
    auto malformed = take(detail::encode_ready("node", CommandCatalog{{true}, false}));
    check(!detail::decode_ready(malformed, "node"), "invalid command at central");
}
}

int main() {
    try {
        replies();
        invalid_values();
        catalog();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
