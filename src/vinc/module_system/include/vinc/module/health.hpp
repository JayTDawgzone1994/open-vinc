#pragma once

#include <vinc/osal/shared_atomic.hpp>
#include <vinc/result.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace vinc {
enum class Health : std::uint32_t {
    Unknown = 0,
    Healthy = 1,
    Degraded = 2,
    Unhealthy = 3
};

constexpr std::string_view health_name(Health level) noexcept {
    switch (level) {
    case Health::Healthy:
        return "healthy";
    case Health::Degraded:
        return "degraded";
    case Health::Unhealthy:
        return "unhealthy";
    case Health::Unknown:
        return "unknown";
    }
    return "unknown";
}

// Owned copy of one generation's latest change. No shared pointers or borrowed text.
struct HealthReport {
    static constexpr std::size_t reason_capacity = 256;
    Health level = Health::Unknown;
    std::uint64_t revision = 0;
    std::uint64_t changed_at_ns = 0;
    std::array<char, reason_capacity> text{};
    std::uint32_t length = 0;

    std::string_view reason() const noexcept {
        return {text.data(), length <= text.size() ? length : 0};
    }

    std::optional<std::uint64_t> changed_ago_ms() const noexcept {
        if (!revision) {
            return std::nullopt;
        }
        constexpr std::uint64_t ns_per_ms = 1'000'000;
        const auto now = osal::monotonic_nanoseconds();
        return now > changed_at_ns ? (now - changed_at_ns) / ns_per_ms : 0;
    }
};

namespace detail {
class ModuleMessageBusAccess;
class ContextRuntime;
}

class HealthReporter {
public:
    HealthReporter() = default;
    HealthReporter(const HealthReporter&) = delete;
    HealthReporter& operator=(const HealthReporter&) = delete;
    Result<void> report(Health level, std::string_view reason = {});

private:
    friend class detail::ModuleMessageBusAccess;
    detail::ContextRuntime* runtime_ = nullptr;
};
}
