#pragma once

#include <vinc/detail/resource_names.hpp>
#include <vinc/message_bus/detail/registration_cleanup.hpp>
#include <vinc/osal/shared_atomic.hpp>
#include <vinc/osal/shared_memory.hpp>
#include <memory>

namespace vinc::message_bus::detail {
// One flag per receiver generation. The format and owner are immutable
// after the creator publishes them. Only the coordinator changes enabled.
struct NotificationFlag {
    static constexpr std::uint64_t signature = 0x56494e4357414b01ULL;
    static constexpr std::uint64_t enabled = 1;
    static constexpr std::uint64_t pending = 2;

    osal::SharedWord format;
    osal::SharedWord owner;
    osal::SharedWord state;

    bool should_notify() noexcept {
        // Every commit participates in the handoff. When disabled the pending
        // bit is ignored, even if several senders beat the first scan.
        const auto previous = osal::shared_fetch_or(state, pending);
        return previous != (enabled | pending);
    }

    void begin_scan() noexcept {
        // Clear before inspecting ANY source. A later commit must be able
        // to signal even if its source was already visited in this round.
        osal::shared_exchange(state, enabled);
    }

    void disable() noexcept {
        osal::shared_store(state, 0);
    }
};
static_assert(sizeof(NotificationFlag) == 3 * sizeof(osal::SharedWord));

// The central peer owns the name. Host mappings can outlive retirement and
// never acquire permission to unlink, even on failed validation.
class NotificationFlagMapping {
    std::shared_ptr<vinc::detail::ResourceNames> resources_;
    osal::SharedMemory memory_;
    osal::SharedMemoryMapping mapping_;
    NotificationFlag* flag_ = nullptr;
    bool creator_ = false;
    std::string name_;

    Result<void> map(std::uint64_t owner, bool initialize);

public:
    ~NotificationFlagMapping();
    static Result<std::shared_ptr<NotificationFlagMapping>> create(std::uint64_t owner,
        std::shared_ptr<vinc::detail::ResourceNames> resources, std::optional<NameCleanupFailure>& cleanup);
    static Result<std::shared_ptr<NotificationFlagMapping>> open(std::uint64_t owner, std::string_view name);
    NotificationFlag& flag() const noexcept {
        return *flag_;
    }
    const std::string& name() const noexcept {
        return name_;
    }
};
}
