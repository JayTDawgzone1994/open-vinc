#include <vinc/module/detail/health_record.hpp>
#include <vinc/module/error.hpp>

namespace vinc::detail {
Result<void> HealthRecord::publish(Health level, std::string_view reason) {
    using module_system::ErrorCode;
    using module_system::ErrorOperation;
    if (!valid_health(level, reason)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ReportHealth});
    }

    const auto previous = read();
    if (previous.revision && previous.level == level && previous.reason() == reason) {
        return {};
    }
    const auto current = osal::shared_load(revision);
    // Never wrap to zero or reuse a revision still held by a preempted reader.
    if (current == UINT64_MAX || previous.revision != current) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::ReportHealth});
    }

    const auto next = current + 1;
    auto& slot = slots[next % slots.size()];
    osal::shared_store(slot.level, static_cast<std::uint32_t>(level));
    osal::shared_store(slot.length, reason.size());
    for (std::size_t i = 0; i < reason.size(); i += word_size) {
        std::uint64_t word = 0;
        for (std::size_t byte = 0; byte < word_size && i + byte < reason.size(); ++byte) {
            const auto value = static_cast<unsigned char>(reason[i + byte]);
            word |= static_cast<std::uint64_t>(value) << (byte * 8);
        }
        osal::shared_store(slot.words[i / word_size], word);
    }
    osal::shared_store(slot.changed, osal::monotonic_nanoseconds());
    osal::shared_store(revision, next);
    return {};
}

HealthReport HealthRecord::read() const noexcept {
    // A hot writer cannot hold up the supervisor. Return unobserved if no
    // coherent revision can be sampled within this query's bounded budget.
    constexpr unsigned attempts = 3;
    for (unsigned attempt = 0; attempt < attempts; ++attempt) {
        const auto selected = osal::shared_load(revision);
        if (!selected) {
            return {};
        }
        const auto& slot = slots[selected % slots.size()];
        const auto level = osal::shared_load(slot.level);
        const auto length = osal::shared_load(slot.length);
        if (level > static_cast<std::uint32_t>(Health::Unhealthy) || length > HealthReport::reason_capacity) {
            return {};
        }

        HealthReport report;
        report.level = static_cast<Health>(level);
        report.revision = selected;
        report.changed_at_ns = osal::shared_load(slot.changed);
        report.length = static_cast<std::uint32_t>(length);
        for (std::size_t i = 0; i < length; i += word_size) {
            const auto word = osal::shared_load(slot.words[i / word_size]);
            for (std::size_t byte = 0; byte < word_size && i + byte < length; ++byte) {
                report.text[i + byte] = static_cast<char>((word >> (byte * 8)) & 0xff);
            }
        }
        if (osal::shared_load(revision) == selected && valid_health(report.level, report.reason())) {
            return report;
        }
    }
    return {};
}
}
