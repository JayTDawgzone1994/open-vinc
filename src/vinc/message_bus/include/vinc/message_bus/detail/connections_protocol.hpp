#pragma once

#include <vinc/message_bus/detail/query_protocol.hpp>
#include <vinc/owner_id.hpp>
#include <tuple>

namespace vinc::message_bus::detail {
inline constexpr std::uint32_t connections_per_page = 32;
// Version, count, and a complete next cursor. Each row repeats its own cursor.
inline constexpr auto cursor_fixed_bytes = 2 * sizeof(std::uint32_t) + sizeof(std::uint64_t);
inline constexpr auto connection_row_bytes = cursor_fixed_bytes + 3 * sizeof(std::uint64_t);
inline constexpr auto connection_page_overhead = response_status_bytes + 2 * sizeof(std::uint32_t) +
    cursor_fixed_bytes + maximum_dedicated_key_bytes;
static_assert(connection_page_overhead + connection_row_bytes + maximum_dedicated_key_bytes <= control::max_payload);

inline bool valid_cursor(const ConnectionCursor& cursor) {
    if (!valid_visibility(cursor.visibility)) {
        return false;
    }

    if (cursor.topic.empty()) {
        return cursor.id == 0 && cursor.role == ConnectionRole::Publisher;
    }

    return valid_topic_key(cursor.topic) && cursor.id != 0 &&
        (cursor.role == ConnectionRole::Publisher || cursor.role == ConnectionRole::Subscriber);
}

inline bool cursor_before(const ConnectionCursor& left, const ConnectionCursor& right) {
    return std::tie(left.topic, left.role, left.id) < std::tie(right.topic, right.role, right.id);
}

inline Result<void> encode_cursor(control::Bytes& bytes, const ConnectionCursor& cursor) {
    auto encoded = control::put_string(bytes, cursor.topic);
    if (!encoded) {
        return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::ListTopicConnections, encoded.error()));
    }

    control::put_u32(bytes, static_cast<std::uint32_t>(cursor.role));
    control::put_u64(bytes, cursor.id);
    return {};
}

inline ConnectionCursor read_cursor(control::Reader& reader, TopicVisibility visibility) {
    ConnectionCursor cursor;
    cursor.topic = reader.string();
    cursor.role = static_cast<ConnectionRole>(reader.u32());
    cursor.id = reader.u64();
    cursor.visibility = visibility;
    return cursor;
}

inline Result<control::Bytes> encode_connections(const TopicConnectionsPage& page) {
    control::Bytes bytes;
    control::put_u32(bytes, query_header(page.next.visibility));
    control::put_u32(bytes, static_cast<std::uint32_t>(page.connections.size()));
    for (const auto& connection : page.connections) {
        auto encoded = encode_cursor(bytes, connection.key);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }

        control::put_u64(bytes, connection.schema);
        control::put_u64(bytes, connection.mid);
        control::put_u64(bytes, connection.ring_epoch);
    }

    auto encoded = encode_cursor(bytes, page.next);
    if (!encoded) {
        return std::unexpected(encoded.error());
    }

    return bytes;
}

inline Result<TopicConnectionsPage> decode_connections(std::span<const std::byte> bytes,
                                                       const ConnectionCursor& after) {
    const auto invalid = [] {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopicConnections});
    };
    control::Reader reader(bytes);
    const auto visibility = read_visibility(reader);
    const auto count = reader.u32();
    if (visibility != after.visibility || count > connections_per_page) {
        return invalid();
    }

    TopicConnectionsPage page;
    auto previous = after;
    for (std::uint32_t index = 0; index < count; ++index) {
        TopicConnection connection;
        connection.key = read_cursor(reader, after.visibility);
        connection.schema = reader.u64();
        connection.mid = reader.u64();
        connection.ring_epoch = reader.u64();
        if (!valid_cursor(connection.key) || connection.key.topic.empty() ||
            !cursor_before(previous, connection.key) || !connection.schema ||
            connection.mid == 0 || connection.mid >= central_owner ||
            (connection.key.role == ConnectionRole::Subscriber && connection.ring_epoch != 0)) {
            return invalid();
        }

        previous = connection.key;
        page.connections.push_back(std::move(connection));
    }

    page.next = read_cursor(reader, after.visibility);
    if (!reader.done() || !valid_cursor(page.next) ||
        (!page.next.topic.empty() && (count == 0 || page.next != previous))) {
        return invalid();
    }

    return page;
}
}
