#pragma once
#include <vinc/message_bus/detail/protocol.hpp>

namespace vinc::message_bus::detail {
inline constexpr std::uint32_t query_version = 4;
inline constexpr std::size_t query_scan_entries = 128;
inline constexpr std::size_t query_page_entries = 16;
inline constexpr std::size_t query_page_bytes = 12 * 1024;
// Hex-encoded query header, generation, filter, last key and schema.
inline constexpr auto query_cursor_bytes = 2 * (4 * sizeof(std::uint32_t) + sizeof(std::uint64_t) +
    maximum_name_bytes + 2 * maximum_dedicated_key_bytes);
inline constexpr auto topic_row_bytes = 2 * sizeof(std::uint32_t) + sizeof(std::uint64_t);
static_assert(3 * sizeof(std::uint32_t) + query_cursor_bytes +
              query_page_entries * (topic_row_bytes + maximum_dedicated_key_bytes) <= query_page_bytes);

inline Error query_error() {
    return {ErrorCode::Protocol, ErrorOperation::ListTopics};
}

inline bool valid_visibility(TopicVisibility visibility) {
    return visibility == TopicVisibility::All || visibility == TopicVisibility::Subscribed ||
           visibility == TopicVisibility::InUse;
}

// The high byte binds every request, reply and opaque cursor to its view
// without increasing the cursor budget for maximum-length dedicated names.
inline constexpr unsigned visibility_shift = 24;
static_assert(query_version < (1u << visibility_shift));

inline std::uint32_t query_header(TopicVisibility visibility) {
    return query_version | (static_cast<std::uint32_t>(visibility) << visibility_shift);
}

inline std::optional<TopicVisibility> read_visibility(control::Reader& reader) {
    const auto header = reader.u32();
    const auto visibility = static_cast<TopicVisibility>(header >> visibility_shift);
    if (!valid_visibility(visibility) || header != query_header(visibility)) {
        return std::nullopt;
    }
    return visibility;
}

inline bool valid_query(const TopicQuery& query) {
    return valid_visibility(query.visibility) && within_address_budget(query.search) &&
           query.search.find('\0') == std::string::npos && query.cursor.size() <= query_cursor_bytes;
}

inline Result<std::string> query_cursor(const TopicQuery& query, const std::string& generation,
    const std::string& after) {
    control::Bytes bytes;
    control::put_u32(bytes, query_header(query.visibility));
    for (const auto* value : {&generation, &query.search, &after}) {
        auto encoded = control::put_string(bytes, *value);
        if (!encoded) {
            return std::unexpected(query_error());
        }
    }
    control::put_u64(bytes, query.schema);
    constexpr char digits[] = "0123456789abcdef";
    std::string cursor;
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned>(byte);
        cursor.push_back(digits[value >> 4]);
        cursor.push_back(digits[value & 15]);
    }
    if (cursor.size() > query_cursor_bytes) {
        return std::unexpected(query_error());
    }
    return cursor;
}

struct QueryPosition {
    std::string generation;
    std::string after;
};

inline Result<QueryPosition> query_position(const TopicQuery& query) {
    if (!valid_query(query)) {
        return std::unexpected(query_error());
    }
    if (query.cursor.empty()) {
        return QueryPosition{};
    }
    if (query.cursor.size() % 2) {
        return std::unexpected(query_error());
    }
    const auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') {
            return value - '0';
        }
        if (value >= 'a' && value <= 'f') {
            return value - 'a' + 10;
        }
        return -1;
    };
    control::Bytes bytes;
    for (std::size_t index = 0; index < query.cursor.size(); index += 2) {
        const auto high = nibble(query.cursor[index]);
        const auto low = nibble(query.cursor[index + 1]);
        if (high < 0 || low < 0) {
            return std::unexpected(query_error());
        }
        bytes.push_back(static_cast<std::byte>((high << 4) | low));
    }
    control::Reader reader(bytes);
    const auto visibility = read_visibility(reader);
    QueryPosition position;
    position.generation = reader.string();
    const auto search = reader.string();
    position.after = reader.string();
    const auto schema = reader.u64();
    if (!reader.done() || visibility != query.visibility || position.generation.empty() ||
        position.generation.size() > maximum_name_bytes || position.after.empty() ||
        !valid_topic_key(position.after) ||
        search != query.search || schema != query.schema) {
        return std::unexpected(query_error());
    }
    return position;
}

inline Result<control::Bytes> encode_query(const TopicQuery& query) {
    auto position = query_position(query);
    if (!position) {
        return std::unexpected(position.error());
    }
    control::Bytes payload;
    control::put_u32(payload, query_header(query.visibility));
    control::put_u64(payload, query.schema);
    for (const auto* value : {&query.search, &query.cursor}) {
        auto encoded = control::put_string(payload, *value);
        if (!encoded) {
            return std::unexpected(query_error());
        }
    }
    return payload;
}

inline bool valid_query_row(const TopicQuery& query, const std::string& previous,
                            const std::string& name, std::uint64_t schema) {
    return name > previous && valid_topic_key(name) && schema != 0 && (!query.schema || schema == query.schema) &&
           name.find(query.search) != name.npos;
}

inline bool valid_continuation(const TopicQuery& query, const QueryPosition& start,
                               const std::string& last, const std::string& cursor) {
    if (cursor.empty()) {
        return true;
    }

    auto continued = query;
    continued.cursor = cursor;
    auto next = query_position(continued);
    return next && next->after > start.after && next->after >= last &&
           (start.generation.empty() || next->generation == start.generation);
}

inline Result<TopicPage> decode_query_page(std::span<const std::byte> bytes, const TopicQuery& query) {
    auto position = query_position(query);
    if (!position || bytes.size() > query_page_bytes) {
        return std::unexpected(query_error());
    }
    control::Reader reader(bytes);
    const auto visibility = read_visibility(reader);
    const auto count = reader.u32();
    if (visibility != query.visibility || count > query_page_entries) {
        return std::unexpected(query_error());
    }
    TopicPage page;
    auto previous = position->after;
    for (std::uint32_t index = 0; index < count; ++index) {
        TopicInfo topic;
        topic.name = reader.string();
        topic.schema = reader.u64();
        topic.publishers = reader.u32();
        if (!valid_query_row(query, previous, topic.name, topic.schema) ||
            topic.publishers > maximum_attached_publishers ||
            (query.visibility == TopicVisibility::InUse && !topic.publishers)) {
            return std::unexpected(query_error());
        }
        previous = topic.name;
        page.topics.push_back(std::move(topic));
    }
    page.next = reader.string();
    if (!reader.done() || !valid_continuation(query, *position, previous, page.next)) {
        return std::unexpected(query_error());
    }

    return page;
}
}
