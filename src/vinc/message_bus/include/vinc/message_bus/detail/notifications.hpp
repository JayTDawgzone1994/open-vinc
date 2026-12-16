#pragma once

#include <vinc/config.hpp>
#include <vinc/message_bus/error.hpp>
#include <vinc/message_bus/detail/notification_flag.hpp>
#include <atomic>
#include <vinc/osal/notification.hpp>
#include <vinc/time.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#ifdef VINC_MESSAGE_BUS_TESTING
#include "bus_test_hooks.hpp"
#endif

namespace vinc::message_bus::detail {
struct NotificationTarget {
    std::uint64_t owner = 0;
    std::string name;
};

struct NotificationDiagnostics {
    std::uint64_t target = 0;
    std::uint64_t failures = 0;
    std::uint64_t retries = 0;
    std::uint64_t recoveries = 0;
    std::uint64_t first_failure = 0;
    bool degraded = false;
    std::optional<Error> last_error;
};

// One bounded process-local summary survives individual route retirement.
struct NotificationTotals {
    std::mutex mutex;
    NotificationDiagnostics value;
    std::uint64_t degraded_routes = 0;
};

// Flag setup failure is independent of OS signal health. Both contribute to the
// existing bounded Host diagnostic without a successful send masking a bad map.
class NotificationFlagHealth {
    std::shared_ptr<NotificationTotals> totals_;
    bool degraded_ = false;

public:
    explicit NotificationFlagHealth(std::shared_ptr<NotificationTotals> totals) : totals_(std::move(totals)) {}
    NotificationFlagHealth(const NotificationFlagHealth&) = delete;
    NotificationFlagHealth& operator=(const NotificationFlagHealth&) = delete;

    ~NotificationFlagHealth() {
        retire();
    }

    // An unused path no longer contributes a current fault. Retiring it
    // must not count as a successful retry or erase the historical cause.
    void retire() {
        if (degraded_) {
            std::lock_guard lock(totals_->mutex);
            totals_->value.degraded = --totals_->degraded_routes != 0;
            degraded_ = false;
        }
    }

    void failed(std::uint64_t owner, Error error) {
        auto timestamp = unix_nanoseconds();
        std::lock_guard lock(totals_->mutex);
        auto& total = totals_->value;
        if (!degraded_) {
            ++totals_->degraded_routes;
            degraded_ = true;
        } else {
            ++total.retries;
        }
        total.degraded = true;
        ++total.failures;
        if (!total.first_failure && timestamp) {
            total.first_failure = *timestamp;
        }
        total.target = owner;
        total.last_error = error;
    }

    void recovered() {
        if (degraded_) {
            std::lock_guard lock(totals_->mutex);
            ++totals_->value.retries;
            ++totals_->value.recoveries;
            totals_->value.degraded = --totals_->degraded_routes != 0;
            degraded_ = false;
        }
    }
};

// A Transport shares this endpoint across Publishers. Only the receive
// dispatcher installs/retries a mapping. Once published it is immutable until
// the last writer snapshot releases the endpoint, including during retirement.
class NotificationFlagWriter {
    NotificationFlagHealth health_;
    std::uint64_t owner_;
    std::string name_;
    Deadline retry_at_{};
    std::shared_ptr<NotificationFlagMapping> mapping_;
    std::atomic<NotificationFlag*> flag_{nullptr};

public:
    NotificationFlagWriter(std::uint64_t owner, const std::shared_ptr<NotificationTotals>& totals)
        : health_(totals), owner_(owner) {}

    void reopen(Deadline now) {
        if (mapping_ || name_.empty() || now < retry_at_) {
            return;
        }

        retry_at_ = now + config::notification_retry_interval;
        auto view = NotificationFlagMapping::open(owner_, name_);
        if (!view) {
            health_.failed(owner_, view.error());
            return;
        }

        mapping_ = std::move(*view);
        flag_.store(&mapping_->flag(), std::memory_order_release);
        health_.recovered();
    }

    Result<void> install(std::string name) {
        if (!name_.empty() && name_ != name) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        }
        name_ = std::move(name);
        reopen(std::chrono::steady_clock::now());
        return {};
    }

    bool should_notify() const noexcept {
        auto* flag = flag_.load(std::memory_order_acquire);
        return !flag || flag->should_notify();
    }
};

enum class NotificationReason { CatchUp, Publication };

// One destination per Publisher/Module generation. The short per-destination lock
// protects its handle and diagnostics, never Bus topology or application callbacks.
// Opening a replacement happens outside that lock on the existing receive worker.
class NotificationDestination {
    NotificationTarget target_;
    std::shared_ptr<NotificationTotals> totals_;
    mutable std::mutex mutex_;
    osal::NotificationSender sender_;
    std::shared_ptr<NotificationFlagWriter> flag_writer_;
    NotificationDiagnostics diagnostics_;
    Deadline retry_at_{};
    std::uint32_t consecutive_failures_ = 0;

    void failed(const Error& error, Deadline now) {
        if (!diagnostics_.first_failure) {
            auto timestamp = unix_nanoseconds();
            diagnostics_.first_failure = timestamp ? *timestamp : 0;
        }
        std::lock_guard total_lock(totals_->mutex);
        auto& total = totals_->value;
        total.target = target_.owner;
        ++total.failures;
        if (!diagnostics_.degraded) {
            ++totals_->degraded_routes;
        }
        total.degraded = true;
        if (!total.first_failure) {
            total.first_failure = diagnostics_.first_failure;
        }
        total.last_error = error;
        ++diagnostics_.failures;
        diagnostics_.degraded = true;
        diagnostics_.last_error = error;
        ++consecutive_failures_;
        retry_at_ = now + config::notification_retry_interval;
    }

    void succeeded() {
        if (diagnostics_.degraded) {
            ++diagnostics_.recoveries;
            std::lock_guard total_lock(totals_->mutex);
            ++totals_->value.recoveries;
            --totals_->degraded_routes;
            totals_->value.degraded = totals_->degraded_routes != 0;
        }
        diagnostics_.degraded = false;
        consecutive_failures_ = 0;
    }

public:
    explicit NotificationDestination(NotificationTarget target, std::shared_ptr<NotificationTotals> totals,
                                     std::shared_ptr<NotificationFlagWriter> flag_writer = {})
        : target_(std::move(target)), totals_(std::move(totals)), flag_writer_(std::move(flag_writer)) {
        diagnostics_.target = target_.owner;
    }

    ~NotificationDestination() {
        // Last snapshot release proves no notifier can still use this route.
        if (diagnostics_.degraded) {
            std::lock_guard total_lock(totals_->mutex);
            --totals_->degraded_routes;
            totals_->value.degraded = totals_->degraded_routes != 0;
        }
    }

    const NotificationTarget& target() const noexcept {
        return target_;
    }

    void reopen(Deadline now) {
        {
            std::lock_guard lock(mutex_);
            if (sender_ && !diagnostics_.degraded) {
                return;
            }
            if (now < retry_at_) {
                return;
            }
            ++diagnostics_.retries;
            {
                std::lock_guard total_lock(totals_->mutex);
                ++totals_->value.retries;
            }
            retry_at_ = now + config::notification_retry_interval;
        }

        auto opened = osal::NotificationSender::open(target_.name);
        std::lock_guard lock(mutex_);
        if (!opened) {
            failed(wrap_error(ErrorCode::Io, ErrorOperation::OpenNotification, opened.error()), now);
            return;
        }

        sender_ = std::move(*opened);
        // Catch up even when no further publication follows route installation.
        auto sent = [&] {
#ifdef VINC_MESSAGE_BUS_TESTING
            return testing::notification_notify(sender_, target_.owner);
#else
            return sender_.notify();
#endif
        }();
        if (!sent) {
            failed(wrap_error(ErrorCode::Io, ErrorOperation::Notify, sent.error()), now);
            return;
        }
        succeeded();
    }

    void notify(Deadline now, NotificationReason reason = NotificationReason::CatchUp) {
        std::lock_guard lock(mutex_);
        const bool backing_off = consecutive_failures_ >= config::notification_send_failures_before_backoff &&
                                 now < retry_at_;
        if (!sender_ || backing_off) {
            return;
        }

        // Only healthy publication routes may claim a wake. Installation,
        // catch-up and recovery always use the OS signal directly.
        if (reason == NotificationReason::Publication && !diagnostics_.degraded &&
            flag_writer_ && !flag_writer_->should_notify()) {
            return;
        }

        // On failure leave the claim alone. Clearing it could erase a newer
        // scan's claim. The bounded receiver wait guarantees another scan.

        auto sent = [&] {
#ifdef VINC_MESSAGE_BUS_TESTING
            return testing::notification_notify(sender_, target_.owner);
#else
            return sender_.notify();
#endif
        }();
        if (!sent) {
            failed(wrap_error(ErrorCode::Io, ErrorOperation::Notify, sent.error()), now);
            return;
        }
        succeeded();
    }

    NotificationDiagnostics diagnostics() const {
        std::lock_guard lock(mutex_);
        return diagnostics_;
    }
};

using NotificationDestinations = std::vector<std::shared_ptr<NotificationDestination>>;

// Publication holds a snapshot, so retiring a route cannot close an in-flight
// sender. Only topology updates allocate; the normal signalling path does not.
class NotificationRoutes {
    // TODO: Switch back to std::atomic<std::shared_ptr<T>> once our supported libc++ versions implement it.
    // Dear C++20, our C++23 project is still waiting for you. :')
    mutable std::mutex snapshot_mutex_;
    std::shared_ptr<const NotificationDestinations> destinations_;

public:
    std::shared_ptr<const NotificationDestinations> snapshot() const {
        std::lock_guard lock(snapshot_mutex_);
        return destinations_;
    }

    void replace(std::shared_ptr<const NotificationDestinations> next) {
        {
            std::lock_guard lock(snapshot_mutex_);
            destinations_.swap(next);
        }
        // Release retired senders outside the snapshot lock: destruction can
        // close native handles and acquire the diagnostics lock.
    }

    void notify(NotificationReason reason = NotificationReason::CatchUp) const {
        auto current = snapshot();
        if (!current || current->empty()) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        for (const auto& destination : *current) {
            destination->notify(now, reason);
        }
    }
};
}
