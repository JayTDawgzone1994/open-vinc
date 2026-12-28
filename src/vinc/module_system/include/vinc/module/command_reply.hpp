#pragma once

#include <vinc/result.hpp>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vinc {
struct CommandValue;
using CommandArray = std::vector<CommandValue>;
using CommandObject = std::map<std::string, CommandValue, std::less<>>;

// Values own their storage. No JSON library or foreign runtime lifetime crosses the hook.
struct CommandValue {
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double,
                                 std::string, CommandArray, CommandObject>;
    Storage value = nullptr;

    CommandValue() = default;
    CommandValue(std::nullptr_t) {}
    template<std::same_as<bool> T>
    CommandValue(T flag) : value(flag) {}
    template<std::signed_integral T> requires (sizeof(T) <= sizeof(std::int64_t))
    CommandValue(T number) : value(static_cast<std::int64_t>(number)) {}
    template<std::unsigned_integral T> requires (!std::same_as<T, bool> && sizeof(T) <= sizeof(std::uint64_t))
    CommandValue(T number) : value(static_cast<std::uint64_t>(number)) {}
    template<std::floating_point T> requires (sizeof(T) <= sizeof(double))
    CommandValue(T number) : value(static_cast<double>(number)) {}
    CommandValue(std::string text) : value(std::move(text)) {}
    CommandValue(std::string_view text) : value(std::string(text)) {}
    CommandValue(const char* text) {
        if (text) {
            value = std::string(text);
        }
    }
    CommandValue(CommandArray items) : value(std::move(items)) {}
    CommandValue(CommandObject fields) : value(std::move(fields)) {}

    friend bool operator==(const CommandValue&, const CommandValue&) = default;
};

struct CommandReply {
    std::int32_t return_code = 0;
    std::optional<CommandObject> data;

    CommandReply() = default;
    // Permit "return 0;" through Result<CommandReply>, without accepting bool or truncation.
    template<std::same_as<std::int32_t> T>
    CommandReply(T code) : return_code(code) {}
    template<std::same_as<std::int32_t> T>
    CommandReply(T code, CommandObject fields) : return_code(code), data(std::move(fields)) {}

    static CommandReply success(CommandObject fields) {
        return CommandReply{0, std::move(fields)};
    }
};

struct CommandCatalog {
    CommandArray commands;
    bool complete = false;
};

namespace detail {
class ModuleMessageBusAccess;
}

// The host seals this per-instance catalog before Ready. Descriptions are advisory;
// they never change argument parsing or prevent an undescribed command from running.
class CommandDescriptions {
public:
    Result<void> describe(std::vector<std::string> path, std::string description,
                          CommandArray arguments = {});
    Result<void> set_complete(bool complete = true);

private:
    friend class detail::ModuleMessageBusAccess;
    CommandCatalog seal();
    std::mutex mutex_;
    CommandCatalog catalog_;
    bool sealed_ = false;
};
}
