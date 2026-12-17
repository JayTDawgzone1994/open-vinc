#pragma once

// Message Bus control-plane codec: exchange ring buffer descriptors, reader identities and topology.
// These frames carry shared-memory names and sizes, never the message payload itself.

#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <vinc/message_bus/detail/runtime.hpp>
#include <vinc/message_bus/detail/error_protocol.hpp>
#include <vinc/owner_id.hpp>
#include <vinc/message_bus/detail/topic_address.hpp>
#include <string_view>

namespace vinc::message_bus::detail {
// Bounded control descriptors; these are protocol/admission limits, not queue defaults.
inline constexpr std::uint32_t maximum_attached_publishers = 32;
inline constexpr std::uint32_t topics_per_page = 32;
inline constexpr std::size_t response_status_bytes = sizeof(std::uint32_t);

// Remote registration and demand records keep the instance separate from
// the Topic field. Only in-process keys and v11 browsing rows use full addresses.
inline constexpr auto demand_row_bytes = 2 * sizeof(std::uint32_t) + maximum_address_bytes + 2 * sizeof(std::uint64_t);
static_assert(response_status_bytes + 2 * sizeof(std::uint32_t) + maximum_address_bytes +
              topics_per_page * demand_row_bytes <= control::max_payload);

inline Result<void> put_remote_address(control::Bytes& out, std::string_view address, ErrorOperation operation) {
    const auto instance = remote_instance(address);
    if (instance.empty() || !valid_address(address)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, operation});
    }

    for (const auto field : {instance, address.substr(instance.size() + 2)}) {
        auto encoded = control::put_string(out, field);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::CapacityExceeded, operation, encoded.error()));
        }
    }
    return {};
}

inline std::string read_remote_address(control::Reader& reader) {
    auto instance = reader.string();
    auto topic = reader.string();
    if (!vinc::detail::valid_instance_name(instance) || topic.starts_with('@') || !valid_address(topic)) {
        return {};
    }

    return "@" + instance + "/" + topic;
}

enum Operation : std::uint16_t {
    // High byte is the Bus protocol version. v1 used 1..6; disjoint identities
    // make older peers reject v11 before interpreting remote addresses.
    Advertise = 0x0b01,
    Subscribe = 0x0b02,
    ClosePublisher = 0x0b03,
    Unsubscribe = 0x0b04,
    Attach = 0x0b05,
    Detach = 0x0b06,
    ListTopics = 0x0b07,
    InspectTopics = 0x0b08,
    ListTopicConnections = 0x0b09,
    EnableNotifications = 0x0b0a,
    NotificationRoutesChanged = 0x0b0b,
    ReleaseBatch = 0x0b0c,
    CheckSource = 0x0b0d,
    SyncPage = 0x0b0e,
    SyncAck = 0x0b0f,
    QueryTopics = 0x0b10,
    InspectTopic = 0x0b11,
    QueryTopicDiagnostics = 0x0b12,
    SubscriberCountChanged = 0x0b13,
    ListSubscribers = 0x0b14,
    PrepareNotificationFlag = 0x0b15,
    NotificationFlagTarget = 0x0b16,
    ImportSource = 0x0b17,
    ExportSource = 0x0b18,
    SubscribeRemote = 0x0b19,
    ListDemands = 0x0b1a
};

// The first page fixes an inclusive ID ceiling. Later registrations cannot
// extend the walk, and removed subscriptions need no server-side cursor.
inline constexpr std::uint32_t subscribers_per_page = 32;
inline constexpr auto subscriber_row_bytes = 2 * sizeof(std::uint64_t) + sizeof(std::uint32_t) + maximum_name_bytes;
static_assert(response_status_bytes + sizeof(std::uint64_t) + 2 * sizeof(std::uint32_t) +
              subscribers_per_page * subscriber_row_bytes <= control::max_payload);

inline bool valid_subscriber_topic(std::string_view name) noexcept {
    return valid_address(name);
}

// The caller discards the entire local result if any page is malformed.
inline Result<bool> append_subscribers(std::span<const std::byte> body, std::vector<SubscriberInfo>& result,
                                       std::uint64_t& after, std::uint64_t& ceiling) {
    const Error invalid{ErrorCode::Protocol, ErrorOperation::SubscribersInfo};
    control::Reader reader(body);
    const auto upper = reader.u64();
    const auto count = reader.u32();
    const auto more = reader.u32();
    if ((after && upper != ceiling) || count > subscribers_per_page || more > 1 ||
        (more && count != subscribers_per_page) || result.size() + count > maximum_ring_buffer_readers) {
        return std::unexpected(invalid);
    }

    for (std::uint32_t index = 0; index < count; ++index) {
        const auto id = reader.u64();
        const auto mid = reader.u64();
        auto name = reader.string();
        if (id <= after || id > upper || !mid || mid > max_module_owner || name.empty() || name.size() > maximum_name_bytes ||
            name.find('\0') != name.npos) {
            return std::unexpected(invalid);
        }

        result.push_back({mid, std::move(name), id});
        after = id;
    }
    if (!reader.done() || (!count && result.empty() && upper != 0) ||
        (more && (after >= upper || result.size() == maximum_ring_buffer_readers))) {
        return std::unexpected(invalid);
    }

    ceiling = upper;
    return more != 0;
}

// Bounds the cleanup work admitted by one control frame.
inline constexpr std::uint32_t maximum_releases_per_batch = 16;
struct EndpointRelease {
    std::uint16_t operation;
    std::uint64_t id;
};

inline constexpr std::uint32_t publisher_slots_present = 1;
inline constexpr std::uint32_t publisher_bytes_present = 2;
inline constexpr std::uint32_t publisher_lazy = 4;
inline constexpr std::uint32_t publisher_options_mask = publisher_slots_present | publisher_bytes_present | publisher_lazy;

inline bool supported_operation(std::uint16_t operation) noexcept {
    return operation >= Advertise && operation <= ListDemands;
}

inline bool browsing_operation(std::uint16_t operation) noexcept {
    return operation == ListTopicConnections || operation == QueryTopics ||
           operation == InspectTopic || operation == QueryTopicDiagnostics || operation == ListSubscribers ||
           operation == ListDemands;
}

inline vinc::Result<void> encode_descriptor(control::Bytes& bytes, const Descriptor& descriptor) {
    control::put_u64(bytes, descriptor.id);
    control::put_u64(bytes, descriptor.owner);
    control::put_u64(bytes, descriptor.schema);
    control::put_u64(bytes, descriptor.rank);
    control::put_u64(bytes, descriptor.epoch);
    control::put_u32(bytes, descriptor.slots);
    control::put_u32(bytes, descriptor.readers);
    control::put_u64(bytes, descriptor.bytes);
    for (const auto* text :
         {&descriptor.control, &descriptor.data, &descriptor.counter, &descriptor.publisher}) {
        auto encoded = control::put_string(bytes, *text);
        if (!encoded) {
            return std::unexpected(
                wrap_error(ErrorCode::CapacityExceeded, ErrorOperation::EncodeDescriptor, encoded.error()));
        }
    }
    return {};
}

inline Descriptor decode_descriptor(control::Reader& reader) {
    Descriptor descriptor;
    descriptor.id = reader.u64();
    descriptor.owner = reader.u64();
    descriptor.schema = reader.u64();
    descriptor.rank = reader.u64();
    descriptor.epoch = reader.u64();
    descriptor.slots = reader.u32();
    descriptor.readers = reader.u32();
    descriptor.bytes = reader.u64();
    descriptor.control = reader.string();
    descriptor.data = reader.string();
    descriptor.counter = reader.string();
    descriptor.publisher = reader.string();
    return descriptor;
}

inline vinc::Result<void> encode_attachment(control::Bytes& bytes, const Attachment& attachment) {
    auto encoded = encode_descriptor(bytes, attachment.descriptor);
    if (!encoded) {
        return std::unexpected(encoded.error());
    }
    control::put_u32(bytes, attachment.reader);
    control::put_u64(bytes, attachment.floor);
    return {};
}

inline Attachment decode_attachment(control::Reader& reader) {
    Attachment attachment;
    attachment.descriptor = decode_descriptor(reader);
    attachment.reader = reader.u32();
    attachment.floor = reader.u64();
    return attachment;
}
}
