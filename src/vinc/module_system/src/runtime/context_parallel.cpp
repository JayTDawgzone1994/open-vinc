#include <vinc/module/detail/context_runtime.hpp>
#include <vinc/module/detail/topic_scheduler.hpp>
#include <vinc/message_bus/detail/runtime.hpp>
#include <algorithm>
#include <array>
#include <unordered_map>

namespace vinc {
namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;

// Keep the shipping path direct until the latency and recovery gates pass.
// Only dedicated fixtures build this same coordinator with coalescing.
#ifdef VINC_TEST_COALESCING
constexpr bool coalesce_publications = true;
#else
constexpr bool coalesce_publications = false;
#endif
}

struct Context::TopicBatch {
    struct Pending {
        std::shared_ptr<Subscription> subscription;
        message_bus::detail::ReadBatch boundary;
        bool finished = false;
    };
    std::vector<Pending> pending;
    bool captured = false;
    std::size_t cursor = 0;
};

Result<bool> Context::pump_topic(TopicBatch& batch) {
    if (!living()) {
        return false;
    }
    if (!batch.captured) {
        // One finite source ceiling per subscription. No payload is copied here.
        for (auto& item : batch.pending) {
            item.finished = false;
            auto captured = message_bus::detail::capture(item.subscription->core);
            if (!captured) {
                if (captured.error().is(message_bus::ErrorCode::Closed)) {
                    item.finished = true;
                    continue;
                }
                return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Pump, captured.error()));
            }
            item.boundary = std::move(*captured);
        }
        batch.captured = true;
    }

    // One delivered message per turn, rotating subscriptions as well as Topics.
    // Yielding retains the original boundary; a hot publisher cannot extend it.
    for (std::size_t count = 0; count < batch.pending.size() && living(); ++count) {
        auto& item = batch.pending[batch.cursor];
        batch.cursor = (batch.cursor + 1) % batch.pending.size();
        if (item.finished) {
            continue;
        }
        auto& subscription = *item.subscription;
        if (message_bus::detail::closed(subscription.core)) {
            item.finished = true;
            continue;
        }
        auto message = subscription.read(item.boundary);
        if (!message) {
            if (message.error().is(message_bus::ErrorCode::NoNewData) ||
                message.error().is(message_bus::ErrorCode::Closed)) {
                item.finished = true;
                continue;
            }
            return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Pump, message.error()));
        }
        if (!living()) {
            return false;
        }
        if (message_bus::detail::closed(subscription.core)) {
            item.finished = true;
            continue;
        }
        // Context-owned identity crosses the Host/Plugin boundary. Keep it only
        // during dispatch, so an exited worker's OS thread ID cannot reject an
        // unrelated application thread that later reuses that ID.
        struct CallbackScope {
            Context& context;
            std::thread::id thread = std::this_thread::get_id();
            explicit CallbackScope(Context& owner) : context(owner) {
                std::lock_guard lock(context.pump_owner_mutex_);
                context.pump_workers_.push_back(thread);
            }
            ~CallbackScope() {
                std::lock_guard lock(context.pump_owner_mutex_);
                std::erase(context.pump_workers_, thread);
            }
        };
        try {
            CallbackScope scope{*this};
            subscription.deliver(std::move(*message));
        } catch (...) {
            const Error error{ErrorCode::HookException, ErrorOperation::SubscriptionCallback};
            runtime_->fail(error);
            return std::unexpected(error);
        }
        return true;
    }
    // The scheduler can reuse this group only after the whole batch drains.
    batch.captured = false;
    batch.cursor = 0;
    return false;
}

Result<void> Context::pump_parallel(PumpOptions options) {
    // Declared before the pool so its IDs survive all in-flight worker calls.
    struct WorkerIdentityCleanup {
        Context& context;
        ~WorkerIdentityCleanup() {
            std::lock_guard lock(context.pump_owner_mutex_);
            context.pump_workers_.clear();
        }
    } identity_cleanup{*this};
    {
        std::lock_guard lock(pump_owner_mutex_);
        // Reserve before starting threads; callback admission must not allocate.
        pump_workers_.reserve(options.topic_workers);
    }
    detail::TopicScheduler scheduler{[this] { runtime_->wake(); }};
    auto started = scheduler.start(options.topic_workers);
    if (!started) {
        return std::unexpected(wrap_error(ErrorCode::ThreadFailed, ErrorOperation::Pump, started.error()));
    }
    Result<void> dispatched;
    try {
        dispatched = dispatch_parallel(scheduler);
    } catch (const std::bad_alloc&) {
        dispatched = std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Pump});
        runtime_->fail(dispatched.error());
    } catch (...) {
        dispatched = std::unexpected(Error{ErrorCode::HookException, ErrorOperation::Pump});
        runtime_->fail(dispatched.error());
    }
    // Release suppression on every return, including a failed dispatch.
    // No worker owns the receiver flag or can rearm it during the join.
    if (coalesce_publications && client_) {
        message_bus::detail::RuntimeAccess::end_parallel_scans(*client_);
    }
    // An escaped coordinator exception must start supervision before joining.
    // Otherwise a callback waiting for living()==false could stall unwinding
    // before the lifecycle thread ever gets a chance to set the stop deadline.
    scheduler.stop();
    if (!dispatched) {
        return dispatched;
    }
    if (auto failure = scheduler.failure()) {
        return std::unexpected(*failure);
    }
    return {};
}

Result<void> Context::rescan_topics(detail::TopicScheduler& scheduler,
                                    std::span<const std::shared_ptr<Subscription>> subscriptions) {
    // The coordinator's snapshot pins the names. Neither the registry nor the
    // scheduler is locked while we inspect Bus state.
    std::array<std::string_view, config::module_topic_scan_batch_size> candidates;
    while (!subscriptions.empty() && living()) {
        const auto count = (std::min)(subscriptions.size(), candidates.size());
        std::size_t ready = 0;
        for (const auto& subscription : subscriptions.first(count)) {
            if (message_bus::detail::needs_dispatch(subscription->core)) {
                candidates[ready] = subscription->topic;
                ++ready;
            }
        }

        // Advance by inspected subscriptions even when only one is active.
        subscriptions = subscriptions.subspan(count);
        if (ready == 0) {
            continue;
        }

        auto scheduled = scheduler.rescan(std::span{candidates}.first(ready));
        if (!scheduled) {
            return std::unexpected(scheduled.error());
        }
    }
    return {};
}

// Separate dispatch from pool ownership so every exception crosses the stop
// boundary before the pool destructor joins. Expected Result failures stay typed.
Result<void> Context::dispatch_parallel(detail::TopicScheduler& scheduler) {
    std::vector<std::shared_ptr<Subscription>> registered;
    while (living()) {
        if (auto failure = scheduler.failure()) {
            return std::unexpected(*failure);
        }
        auto control = pump_control();
        if (!control) {
            return std::unexpected(control.error());
        }
        if (!living()) {
            break;
        }

        std::vector<std::shared_ptr<Subscription>> retired;
        std::vector<std::shared_ptr<Subscription>> snapshot;
        bool changed;
        {
            std::lock_guard lock(subscriptions_mutex_);
            retire_closed(retired);
            changed = registered != subscriptions_;
            if (changed) {
                snapshot = subscriptions_;
            }
        }

        // Exactly once per round, including the initial and membership-change
        // rounds. Never clear after inspection or between candidate batches.
        if (coalesce_publications && client_) {
            const bool empty = changed ? snapshot.empty() : registered.empty();
            if (!empty) {
                message_bus::detail::RuntimeAccess::begin_parallel_scan(*client_);
            } else if (changed) {
                message_bus::detail::RuntimeAccess::end_parallel_scans(*client_);
            }
        }

        if (changed) {
            // Rebuild only after a membership change. Workers retain their own
            // finite batch until completion, including during same-name handoff.
            std::unordered_map<std::string, TopicBatch> groups;
            for (const auto& subscription : snapshot) {
                groups[subscription->topic].pending.push_back({subscription, {}, false});
            }
            for (const auto& previous : registered) {
                if (!groups.contains(previous->topic)) {
                    scheduler.remove(previous->topic);
                }
            }
            registered.swap(snapshot);
            for (auto& [topic, batch] : groups) {
                auto task = std::make_shared<detail::TopicScheduler::Task>(
                    [this, work = std::move(batch)]() mutable -> Result<bool> {
                        try {
                            return pump_topic(work);
                        } catch (const std::bad_alloc&) {
                            const Error error{ErrorCode::ResourceExhausted, ErrorOperation::Pump};
                            runtime_->fail(error);
                            return std::unexpected(error);
                        } catch (...) {
                            const Error error{ErrorCode::HookException, ErrorOperation::SubscriptionCallback};
                            runtime_->fail(error);
                            return std::unexpected(error);
                        }
                    });
                auto submitted = scheduler.submit(topic, std::move(task));
                if (!submitted) {
                    return std::unexpected(submitted.error());
                }
            }
        } else {
            auto scheduled = rescan_topics(scheduler, registered);
            if (!scheduled) {
                return std::unexpected(scheduled.error());
            }
        }

        // Workers continue finite turns independently. Only this caller consumes
        // the Host notification; empty work never wakes it into a resubmit spin.
        if (control->callbacks == 0 && control->commands == 0 && living()) {
            runtime_->wait(Deadline::max());
        }
    }
    return {};
}
}
