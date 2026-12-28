#pragma once
#include <vinc/bag/bag.hpp>
#include <vinc/message_bus/detail/topic_address.hpp>
#include <span>
#include <functional>
struct sqlite3;

namespace vinc::bag::detail {
// Preserve all historical local names, including pre-network '@' spellings.
// Keep the original remote grammar too. A stored '!'-prefixed local part
// predates dedicated endpoints and does not authorize a live subscription.
inline bool stored_topic_name(std::string_view name) {
    if (name.size() <= config::bag_name_bytes) {
        return !name.empty();
    }
    const auto instance = message_bus::detail::remote_instance(name);
    if (!vinc::detail::valid_instance_name(instance)) {
        return false;
    }
    const auto local = name.substr(instance.size() + 2);
    return !local.empty() && !local.starts_with('@') && local.size() <= config::bag_name_bytes &&
           local.find('\0') == local.npos && message_bus::detail::valid_topic_separators(local);
}

// A single guarded read transaction streams metadata in bounded batches.
// A failed query may already have delivered a prefix. The borrowed batch
// is valid only during the call and the consumer must not retain it.
using InfoSink = std::function<Result<void>(Info&)>;
Result<void> inspect_batches(const std::filesystem::path& directory, const InfoSink& consume);

struct Record {
    message_bus::detail::ImageDelivery message;
    std::uint64_t retained_bytes = 0;
    std::uint64_t receive_ns = 0;
};

class Database {
    sqlite3* db_ = nullptr;

public:
    Database() = default;
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Result<void> create(const std::filesystem::path&, const Options&);
    Result<void> begin();
    Result<void> topic(const Topic&);
    Result<void> append(const Record&, std::span<const std::byte>);
    Result<void> commit(const Counters&, bool completed);
    void rollback() noexcept;
    Result<void> close();
};
}
