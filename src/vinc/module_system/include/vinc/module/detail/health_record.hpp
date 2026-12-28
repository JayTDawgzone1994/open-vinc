#pragma once

#include <vinc/module/health.hpp>
#include <vinc/osal/detail/utf8.hpp>

namespace vinc::detail {
inline bool valid_health(Health level, std::string_view reason) noexcept {
    return level <= Health::Unhealthy && reason.size() <= HealthReport::reason_capacity &&
           reason.find('\0') == std::string_view::npos && osal::detail::valid_utf8_encoding(reason);
}

// A writer interrupted before publishing the next revision cannot damage the
// selected slot. Readers can overlap a subsequent reuse, so even the UTF-8
// payload uses IPC atomics. A version check alone cannot protect ordinary bytes.
struct HealthRecord {
    static constexpr std::size_t word_size = sizeof(osal::SharedWord);
    static_assert(HealthReport::reason_capacity % word_size == 0);
    struct Slot {
        osal::SharedWord level;
        osal::SharedWord changed;
        osal::SharedWord length;
        std::array<osal::SharedWord, HealthReport::reason_capacity / word_size> words;
    };
    osal::SharedWord revision;
    std::array<Slot, 2> slots;

    // Writers are serialized in the owning Host only. Never lock across processes.
    Result<void> publish(Health level, std::string_view reason);
    HealthReport read() const noexcept;
};
static_assert(sizeof(HealthRecord) == 568);
}
