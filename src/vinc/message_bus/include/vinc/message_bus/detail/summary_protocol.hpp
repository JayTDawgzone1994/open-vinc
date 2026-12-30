#pragma once

#include <vinc/message_bus/detail/query_protocol.hpp>

namespace vinc::message_bus::detail {
inline Error summary_error() {
    return {ErrorCode::Protocol, ErrorOperation::InspectTopics};
}

// Reserve space for version, count and a length-prefixed continuation before
// reading any counters. The size is the wire representation, never sizeof(row).
inline constexpr std::size_t summary_header_bytes = 3 * sizeof(std::uint32_t) + query_cursor_bytes;
inline constexpr std::size_t summary_row_bytes = 3 * sizeof(std::uint32_t) + 3 * sizeof(std::uint64_t);
inline constexpr std::size_t summary_publisher_bytes = 5 * sizeof(std::uint64_t);
inline constexpr std::size_t summary_reader_pairs = maximum_ring_buffer_readers;
static_assert(summary_header_bytes + summary_row_bytes + maximum_dedicated_key_bytes +
              maximum_attached_publishers * summary_publisher_bytes <= query_page_bytes);
static_assert(query_page_bytes + response_status_bytes <= control::max_payload);

class SummaryBudget {
public:
    bool admit(std::size_t name_bytes, std::size_t publishers, std::size_t subscribers) {
        if (name_bytes > maximum_dedicated_key_bytes || publishers > maximum_attached_publishers ||
            subscribers > maximum_ring_buffer_readers || rows_ >= query_page_entries) {
            return false;
        }

        const auto bytes = summary_row_bytes + name_bytes + publishers * summary_publisher_bytes;
        const auto pairs = publishers * subscribers;
        // A single legal high-fan-out row must make progress, even when it
        // consumes more than a normal page. Never split its Publisher set.
        if (bytes > remaining_ || (rows_ != 0 && pairs_ + pairs > summary_reader_pairs)) {
            return false;
        }

        remaining_ -= bytes;
        pairs_ += pairs;
        ++rows_;
        return true;
    }

private:
    std::size_t remaining_ = query_page_bytes - summary_header_bytes;
    std::size_t pairs_ = 0;
    std::size_t rows_ = 0;
};

// The registry admits whole rows before sampling. The encoder checks the
// actual byte count as a backstop if the wire format ever changes.
inline Result<control::Bytes> encode_summary_page(const TopicSummaryPage& page,
                                                  TopicVisibility visibility = TopicVisibility::All) {
    control::Bytes bytes;
    control::put_u32(bytes, query_header(visibility));
    control::put_u32(bytes, static_cast<std::uint32_t>(page.topics.size()));
    for (const auto& topic : page.topics) {
        auto name = control::put_string(bytes, topic.name);
        if (!name) {
            return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::InspectTopics, name.error()));
        }

        control::put_u64(bytes, topic.schema);
        control::put_u32(bytes, topic.subscribers);
        control::put_u64(bytes, topic.lost_messages);
        control::put_u64(bytes, topic.oversized_messages);
        control::put_u32(bytes, static_cast<std::uint32_t>(topic.publishers.size()));
        for (const auto& publisher : topic.publishers) {
            control::put_u64(bytes, publisher.id);
            control::put_u64(bytes, publisher.published);
            control::put_u64(bytes, publisher.collisions);
            control::put_u64(bytes, publisher.current_wait_ns);
            control::put_u64(bytes, publisher.ring_epoch);
        }
    }

    auto next = control::put_string(bytes, page.next);
    if (!next) {
        return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::InspectTopics, next.error()));
    }

    if (bytes.size() > query_page_bytes) {
        return std::unexpected(summary_error());
    }

    return bytes;
}

inline Result<TopicSummaryPage> decode_summary_page(std::span<const std::byte> bytes, const TopicQuery& query) {
    auto start = query_position(query);
    if (!start || bytes.size() > query_page_bytes) {
        return std::unexpected(summary_error());
    }

    control::Reader reader(bytes);
    const auto visibility = read_visibility(reader);
    const auto count = reader.u32();
    if (visibility != query.visibility || count > query_page_entries) {
        return std::unexpected(summary_error());
    }

    TopicSummaryPage page;
    SummaryBudget budget;
    auto previous = start->after;
    for (std::uint32_t index = 0; index < count; ++index) {
        TopicSummary topic;
        topic.name = reader.string();
        topic.schema = reader.u64();
        topic.subscribers = reader.u32();
        topic.lost_messages = reader.u64();
        topic.oversized_messages = reader.u64();
        const auto publishers = reader.u32();
        if (!valid_query_row(query, previous, topic.name, topic.schema) ||
            (query.visibility != TopicVisibility::All && !topic.subscribers) ||
            (query.visibility == TopicVisibility::InUse && !publishers) ||
            !budget.admit(topic.name.size(), publishers, topic.subscribers)) {
            return std::unexpected(summary_error());
        }

        std::uint64_t previous_id = 0;
        topic.publishers.reserve(publishers);
        for (std::uint32_t item = 0; item < publishers; ++item) {
            PublisherSummary publisher;
            publisher.id = reader.u64();
            publisher.published = reader.u64();
            publisher.collisions = reader.u64();
            publisher.current_wait_ns = reader.u64();
            publisher.ring_epoch = reader.u64();
            if (publisher.id <= previous_id) {
                return std::unexpected(summary_error());
            }

            previous_id = publisher.id;
            topic.publishers.push_back(publisher);
        }

        previous = topic.name;
        page.topics.push_back(std::move(topic));
    }

    page.next = reader.string();
    if (!reader.done() || !valid_continuation(query, *start, previous, page.next)) {
        return std::unexpected(summary_error());
    }

    return page;
}
}
