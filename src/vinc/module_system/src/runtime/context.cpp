#include <vinc/module/detail/context_image_access.hpp>
#include <vinc/module/detail/management.hpp>
#include <vinc/module/detail/context_runtime.hpp>
#include <vinc/config.hpp>
#include <algorithm>

namespace vinc {
Result<void> HealthReporter::report(Health level, std::string_view reason) {
    if (!runtime_) {
        return std::unexpected(Error{module_system::ErrorCode::NotRunning,
                                     module_system::ErrorOperation::ReportHealth});
    }
    return runtime_->report_health(level, reason);
}

Result<Context::Subscription::Delivery> Context::Subscription::read(
    const message_bus::detail::ReadBatch& boundary) {
    if (loan_callback) {
        auto result = message_bus::detail::read_loan_batch(core, boundary, *schema);
        if (!result) {
            return std::unexpected(result.error());
        }

        return Delivery{std::move(*result)};
    }

    if (image_callback) {
        auto result = message_bus::detail::read_image_batch(core, boundary);
        if (!result) {
            return std::unexpected(result.error());
        }

        return Delivery{std::move(*result)};
    }

    auto result = message_bus::detail::read_batch(core, boundary, *schema, factory);
    if (!result) {
        return std::unexpected(result.error());
    }

    return Delivery{std::move(*result)};
}

void Context::Subscription::deliver(Delivery delivery) {
    if (loan_callback) {
        loan_callback(*std::get<std::unique_ptr<message_bus::detail::ReadLease>>(delivery));
    } else if (image_callback) {
        image_callback(std::move(std::get<message_bus::detail::ImageDelivery>(delivery)));
    } else {
        callback(std::move(std::get<std::unique_ptr<BaseMessage>>(delivery)));
    }
}

Result<message_bus::detail::ImageSubscriber> detail::ContextImageAccess::subscribe(
    Context& context, std::string topic, std::uint64_t schema_hash,
    std::function<void(message_bus::detail::ImageDelivery)> callback, message_bus::SubscriberOptions options) {
    using module_system::ErrorCode;
    using module_system::ErrorOperation;
    if (!callback) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::AccessMessageBus});
    }

    auto access = context.client();
    if (!access) {
        return std::unexpected(access.error());
    }

    auto subscriber = message_bus::detail::ImageAccess::subscribe(access->get(), topic, schema_hash, options);
    if (!subscriber) {
        return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::AccessMessageBus, subscriber.error()));
    }

    auto notifications = message_bus::detail::enable_notifications(message_bus::detail::ImageAccess::core(*subscriber));
    if (!notifications) {
        return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::AccessMessageBus, notifications.error()));
    }

    auto subscription = std::make_shared<Context::Subscription>();
    subscription->topic = std::move(topic);
    subscription->core = message_bus::detail::ImageAccess::core(*subscriber);
    subscription->image_callback = std::move(callback);
    context.register_callback(std::move(subscription));
    return subscriber;
}

Result<std::unique_ptr<detail::ContextLock>> detail::ContextLockAccess::lock(
    Context& context, std::uint64_t id, Deadline deadline) {
    if (!context.runtime_ || !context.living()) {
        return std::unexpected(Error{module_system::ErrorCode::ResourcesUnavailable,
                                     module_system::ErrorOperation::AccessLock});
    }
    return context.runtime_->lock(id, deadline);
}

namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;

struct PumpGuard {
    std::atomic_flag& active;
    std::mutex& mutex;
    std::condition_variable& finished;
    std::thread::id& owner;
    std::thread::id previous;
    PumpGuard(std::atomic_flag& flag, std::mutex& lock, std::condition_variable& completion,
              std::thread::id& thread)
        : active(flag), mutex(lock), finished(completion), owner(thread) {
        std::lock_guard guard(mutex);
        previous = owner;
        owner = std::this_thread::get_id();
    }
    ~PumpGuard() {
        {
            std::lock_guard guard(mutex);
            owner = previous;
            active.clear();
        }
        // Use object-owned synchronization across Host/Plugin images. Some
        // standard libraries implement atomic_flag waits through image-local pools.
        finished.notify_all();
    }
};
}

bool Context::living() const noexcept {
    return runtime_ && runtime_->living();
}

Result<rpc::detail::Address> Context::prepare_rpc_call(std::string_view address) {
    {
        std::lock_guard lock(pump_owner_mutex_);
        const auto caller = std::this_thread::get_id();
        const bool worker = std::find(pump_workers_.begin(), pump_workers_.end(), caller) != pump_workers_.end();
        if (pump_owner_ == caller || worker) {
            return std::unexpected(Error{rpc::ErrorCode::BlockingCallInPump, rpc::ErrorOperation::Call});
        }
    }

    if (!living()) {
        return std::unexpected(Error{rpc::ErrorCode::Closed, rpc::ErrorOperation::Call});
    }

    auto target = rpc::detail::parse_address(address);
    if (!target) {
        return std::unexpected(target.error());
    }

    if (target->module == runtime_->module_name()) {
        return std::unexpected(Error{rpc::ErrorCode::SynchronousSelfCall, rpc::ErrorOperation::Call});
    }

    return target;
}

Result<std::reference_wrapper<message_bus::Client>> Context::client() {
    if (!client_) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::AccessMessageBus});
    }

    if (!living()) {
        return std::unexpected(Error{ErrorCode::Closing, ErrorOperation::AccessMessageBus});
    }

    return std::ref(*client_);
}

void Context::retire_closed(std::vector<std::shared_ptr<Subscription>>& retired) {
    // Caller holds the registry lock. Release captured user objects only after
    // unlocking; their destructors may themselves call application/SDK code.
    for (auto& item : subscriptions_) {
        if (!message_bus::detail::closed(item->core)) {
            continue;
        }

        if (retired.empty()) {
            // Allocate before moving anything. A failed reserve must leave the
            // registry intact, and a scan with no closed entries needs no buffer.
            retired.reserve(subscriptions_.size());
        }
        retired.push_back(std::move(item));
    }
    if (!retired.empty()) {
        std::erase(subscriptions_, nullptr);
    }

    // A full scan pays for the next live_count + 1 registrations. Pure growth
    // scans geometrically; repeated close/add without pumping stays bounded
    // by the active population rather than the vector's historical capacity.
    registrations_until_sweep_ = subscriptions_.size() + 1;
}

void Context::register_callback(std::shared_ptr<Subscription> subscription) {
    std::vector<std::shared_ptr<Subscription>> retired;
    {
        std::lock_guard lock(subscriptions_mutex_);
        if (registrations_until_sweep_ == 0) {
            retire_closed(retired);
        }
        subscriptions_.push_back(std::move(subscription));
        --registrations_until_sweep_;
    }
    runtime_->wake();
}

Result<PumpStats> Context::pump_batch() {
    PumpStats result;
    if (!living()) {
        result.stopped = true;
        return result;
    }

    struct Pending {
        std::shared_ptr<Subscription> subscription;
        message_bus::detail::ReadBatch boundary;
    };
    std::vector<Pending> pending;
    std::vector<std::shared_ptr<Subscription>> retired;
    {
        std::lock_guard lock(subscriptions_mutex_);
        retire_closed(retired);
        for (const auto& subscription : subscriptions_) {
            // Only the nonblocking local check belongs under the registry lock.
            // An idle subscription has an empty batch even if it wakes later.
            if (!message_bus::detail::needs_dispatch(subscription->core)) {
                continue;
            }

            // Avoid allocating on idle passes. Keep one allocation for a burst.
            if (pending.empty()) {
                pending.reserve(subscriptions_.size());
            }
            pending.push_back({subscription, {}});
        }
    }

    // Freeze every source boundary before invoking any callback or command hook.
    for (auto& item : pending) {
        auto captured = message_bus::detail::capture(item.subscription->core);
        if (!captured) {
            if (captured.error().is(message_bus::ErrorCode::Closed)) {
                continue;
            }

            return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Pump, captured.error()));
        }

        item.boundary = std::move(*captured);
    }

    auto control = pump_control();
    if (!control) {
        return std::unexpected(control.error());
    }
    result = *control;
    for (auto& item : pending) {
        auto& subscription = *item.subscription;
        const auto before = message_bus::detail::stats(subscription.core);
        while (living() && !message_bus::detail::closed(subscription.core)) {
            auto message = subscription.read(item.boundary);
            if (!message) {
                if (message.error().is(message_bus::ErrorCode::NoNewData) ||
                    message.error().is(message_bus::ErrorCode::Closed)) {
                    break;
                }

                return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Pump, message.error()));
            }

            if (!living() || message_bus::detail::closed(subscription.core)) {
                break;
            }

            try {
                subscription.deliver(std::move(*message));
            } catch (...) {
                const Error error{ErrorCode::HookException, ErrorOperation::SubscriptionCallback};
                // Latch at Host level: ignoring the returned Result cannot keep this Module alive.
                runtime_->fail(error);
                return std::unexpected(error);
            }

            ++result.callbacks;
        }

        result.lost_messages += message_bus::detail::stats(subscription.core).lost_messages - before.lost_messages;
    }

    result.stopped = !living();
    return result;
}

Result<PumpStats> Context::pump_control() {
    PumpStats result;
    if (!living()) {
        result.stopped = true;
        return result;
    }
    auto rpc_work = rpc_.pump();
    if (!rpc_work) {
        auto error = wrap_error(ErrorCode::RpcFailed, ErrorOperation::Pump, rpc_work.error());
        runtime_->fail(error);
        return std::unexpected(error);
    }
    result.callbacks += rpc_work->requests + rpc_work->completions;

    if (!living()) {
        result.stopped = true;
        return result;
    }

    auto parameters = param.pump();
    if (!parameters) {
        if (parameters.error().is(param::ErrorCode::CallbackFailed)) {
            auto error = wrap_error(ErrorCode::HookException, ErrorOperation::ParamCallback, parameters.error());
            runtime_->fail(error);
            return std::unexpected(error);
        }
        if (!living()) {
            result.stopped = true;
            return result;
        }
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::Pump, parameters.error()));
    }
    result.callbacks += *parameters;

    auto dispatched = runtime_->commands();
    if (!dispatched) {
        return std::unexpected(dispatched.error());
    }

    result.commands = *dispatched;
    result.stopped = !living();
    return result;
}

Result<PumpStats> Context::pumpOnce() {
    if (!runtime_) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::Pump});
    }

    if (pumping_.test_and_set()) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::Pump});
    }

    PumpGuard guard{pumping_, pump_owner_mutex_, pump_finished_, pump_owner_};
    return pump_batch();
}

Result<void> Context::pumpLoop(PumpOptions options) {
    if (!runtime_) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::Pump});
    }

    if (pumping_.test_and_set()) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::Pump});
    }

    PumpGuard guard{pumping_, pump_owner_mutex_, pump_finished_, pump_owner_};
    if (options.topic_workers > config::module_topic_worker_limit) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Pump});
    }
    if (options.topic_workers != 0) {
        return pump_parallel(options);
    }
    while (living()) {
        auto pumped = pump_batch();
        if (!pumped) {
            return std::unexpected(pumped.error());
        }

        if (pumped->callbacks == 0 && pumped->commands == 0 && living()) {
            runtime_->wait(Deadline::max());
        }
    }

    return {};
}

Result<void> Context::waitForWork(Deadline deadline) {
    if (!runtime_) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::WaitForWork});
    }

    // Admission precedes both notification consumption and the stopped check.
    // The same guard also keeps Host teardown from closing an active receiver.
    if (pumping_.test_and_set()) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::WaitForWork});
    }

    PumpGuard guard{pumping_, pump_owner_mutex_, pump_finished_, pump_owner_};
    if (living() && std::chrono::steady_clock::now() < deadline) {
        runtime_->wait(deadline);
    }

    return {};
}
}

namespace vinc {
Result<ModulePage> Context::list_modules(MID after, Deadline deadline) {
    if (!runtime_ || !living()) {
        return std::unexpected(Error{module_system::ErrorCode::NotRunning,
            module_system::ErrorOperation::ListModules});
    }

    return runtime_->list_modules(after, deadline);
}
}

namespace vinc::detail {
struct ManagementAccess {
    static ContextRuntime* get(Context& context) {
        return context.runtime_;
    }
};

Result<CommandObject> management_call(Context& context, std::string_view method,
                                      const CommandObject& params, Deadline deadline) {
    auto* runtime = ManagementAccess::get(context);
    if (!runtime) {
        return std::unexpected(Error{module_system::ErrorCode::NotRunning, module_system::ErrorOperation::Command});
    }
    return runtime->manage(method, params, deadline);
}
}
