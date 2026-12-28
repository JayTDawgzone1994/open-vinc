#pragma once
#include <vinc/module/command_reply.hpp>
#include <string_view>

namespace vinc::control_api::detail {
// External lines exclude their LF delimiter. This allocation budget is
// independent of the smaller internal management channel's framing.
inline constexpr std::size_t request_bytes = 64 * 1024;
inline constexpr std::size_t response_bytes = 128 * 1024;
inline constexpr std::size_t depth_limit = 16;
inline constexpr std::size_t node_limit = 4096;

struct Request {
    // The serialized scalar is also a unique key distinguishing 1 from "1".
    std::string id;
    std::string method;
    CommandObject params;
    CommandObject rejection;
};

std::optional<Request> parse(std::string_view line);
CommandObject reject(int code, std::string_view reason);
std::string respond(std::string_view id, const CommandObject& body);
std::string serialize(const CommandObject& object);
}
