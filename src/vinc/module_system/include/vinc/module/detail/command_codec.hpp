#pragma once

#include <vinc/control/protocol.hpp>
#include <vinc/module/command_reply.hpp>
#include <span>

namespace vinc::detail {
inline constexpr std::size_t reply_data_limit = 8 * 1024;
inline constexpr std::size_t reply_depth_limit = 8;
inline constexpr std::size_t reply_node_limit = 512;
inline constexpr std::size_t catalog_limit = 12 * 1024;

Result<control::Bytes> encode_command_object(const CommandObject& object,
    std::size_t limit = reply_data_limit, std::size_t depth = reply_depth_limit,
    std::size_t nodes = reply_node_limit);
Result<CommandObject> decode_command_object(std::span<const std::byte> bytes,
    std::size_t limit = reply_data_limit, std::size_t depth = reply_depth_limit,
    std::size_t nodes = reply_node_limit);

Result<control::Bytes> encode_command_reply(const CommandReply& reply);
Result<CommandReply> decode_command_reply(std::span<const std::byte> bytes);
Result<control::Bytes> encode_ready(std::string_view name, CommandCatalog catalog);
Result<CommandCatalog> decode_ready(std::span<const std::byte> bytes, std::string_view expected_name);
}
