#include "../../../../tests/support/manager.hpp"
// Use the actual supervisor and real child, with deterministic exception/exit checkpoints.
#include "../src/host/module_manager.cpp"
#include <iostream>

namespace {
using namespace vinc;
using Point = module_system::test::Point;
constexpr auto test_timeout = std::chrono::seconds(8);
constexpr auto retry_interval = std::chrono::milliseconds(10);
std::atomic<int> injection{-1};
std::atomic<bool> exit_confirmed{false};
std::atomic<bool> fail_notification{false};
std::atomic<bool> dispatched_after_exit{false};
std::atomic<bool> reject_before_spawn{false};
std::mutex notification_mutex;
std::vector<std::string> ready_notifications;
std::string rejected_notification;
osal::NotificationReceiver conflicting_notification;
void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
template<class T> T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
    return std::move(*result);
}
void test_record_lifetime() {
    Record record;
    record.snapshot.mid = 1;
    record.snapshot.state = ModuleState::Running;
    const Error fault{module_system::ErrorCode::ObserveFailed, module_system::ErrorOperation::ObserveExit};
    record_failure(record, fault);
    const auto original_deadline = record.stop_deadline;
    for (int attempt = 0; attempt < 3; ++attempt) {
        record_failure(record, fault);
    }
    check(record.stop_deadline == original_deadline, "repeated failures must not postpone termination");
    record.pending_waiter = true;
    record.pending_request = 7;
    record.pending_generation = 1;
    record.response = control::Frame{control::Kind::Response, detail::commands, detail::execute, 7};
    {
        CommandWaiter waiter{record};
        retire_command(record);
        record.snapshot.generation = 2;
        retire_command(record);
        check(record.response && record.response->request == 7 && record.pending_generation == 1,
              "exit and generation reset preserve reply identity");
    }
    check(!record.pending_waiter && !record.response && !record.pending_request,
          "waiter exception cleanup discards completed result and releases busy");
    record.pending_request = 8;
    record.pending_waiter = true;
    {
        CommandWaiter waiter{record};
    }
    check(record.pending_request == 8 && !record.pending_waiter, "unknown outcome retains in-flight request");
    retire_command(record);
    check(!record.pending_request, "confirmed exit retires abandoned request");
}
}
namespace vinc::module_system::test {
Result<osal::TerminateResult> terminate_process(osal::Process& child) {
    return child.terminate();
}

void checkpoint(Point point, osal::Process* child, std::string_view resource) {
    if (point == Point::NotificationReserved && reject_before_spawn.load()) {
        throw std::bad_alloc();
    }
    if (point == Point::NotificationReserved && fail_notification.exchange(false)) {
        std::lock_guard lock(notification_mutex);
        rejected_notification = resource;
        conflicting_notification = take(osal::NotificationReceiver::create(resource));
    }
    if (point == Point::NotificationReady) {
        std::lock_guard lock(notification_mutex);
        ready_notifications.emplace_back(resource);
    }
    if (point == Point::InvalidNameDispatch) {
        dispatched_after_exit = true;
        throw std::runtime_error("would dispatch after exit without a live session");
    }
    int expected = static_cast<int>(point);
    if (!injection.compare_exchange_strong(expected, -1)) {
        return;
    }
    if (point == Point::ResponseSaved || point == Point::NamePending) {
        auto requested = child->terminate();
        auto exited = child->wait_until(control::Clock::now() + test_timeout);
        exit_confirmed = requested && exited;
        return;
    }
    throw std::bad_alloc();
}
}
namespace {
// Optional stress mode. Faults occur after reservation, before creating a child.
// A separate scale mode exercises the complete native launch and drain path.
void churn(ModuleManager& manager, const std::string& type) {
    constexpr int batch = 20;
    constexpr int trials = 10000;
    reject_before_spawn = true;
    const auto begin = control::Clock::now();
    for (int n = 0; n < trials; n += batch) {
        std::array<MID, batch> mids{};
        for (auto& mid : mids) {
            mid = take(manager.start_module(type));
        }
        for (const auto mid : mids) {
            auto result = manager.wait_started(mid);
            check(!result && result.error().is(module_system::ErrorCode::ResourceExhausted),
                  "injected startup error changed");
        }
        if ((n + batch) % 1000 == 0) {
            std::cout << "rejected=" << n + batch << " rows=" << manager.snapshots().size()
                      << " live=" << manager.snapshots(false).size() << std::endl;
        }
    }
    reject_before_spawn = false;
    std::cout << "churn_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
        control::Clock::now() - begin).count() << std::endl;
}

void lifecycle_case(const char* library, std::string_view mode) {
    auto manager = take(vinc::test::create_manager());
    ModuleType type;
    type.name = "helper";
    type.library = std::filesystem::absolute(library);
    type.policy.max_restarts = 0;
    check(bool(manager->register_module_type(type)), "register lifecycle helper");
    const auto launch = [&](const std::string& name) {
        const auto mid = take(manager->start_module(type.name, {"--name", name}));
        auto started = manager->wait_started(mid);
        if (!started) {
            std::cerr << "Failed starting " << name << " MID=" << mid << std::endl;
            throw std::runtime_error(error_to_string(started.error()));
        }
        return mid;
    };
    const auto stop = [&](MID mid) {
        check(bool(manager->stop_module(mid, control::Clock::now() + test_timeout)), "helper stop");
    };
    if (mode == "name_exit") {
        injection = static_cast<int>(Point::NamePending);
        const auto mid = take(manager->start_module(type.name, {"--name", "pending"}));
        auto outcome = manager->wait_started(mid);
        check(exit_confirmed, "pending name fixture missed the exit");
        check(!dispatched_after_exit, "Manager tried to admit a dead Host after clearing its session");
        check(!outcome && outcome.error().is(module_system::ErrorCode::ProcessExited), "lost early exit");
        const auto dead = manager->inspect(mid);
        check(dead && dead->last_exit && dead->name.empty(), "dead Host claimed a name");
        stop(launch("pending"));
    } else if (mode == "replacement") {
        std::shared_ptr<detail::ManagerAccess::StartTicket> ticket;
        const auto first = take(detail::ManagerAccess::start(*manager, type.name, {"--name", "same"},
                                                            {}, false, &ticket));
        check(bool(manager->wait_started(first)), "first admission");
        std::shared_ptr<const detail::ModuleEvidence> stop_pin;
        check(bool(detail::ManagerAccess::pin_stop(*manager, first, stop_pin)), "accept stop");
        stop(first);
        const auto second = launch("same");
        const auto receipt = take(detail::ManagerAccess::wait_for_start(ticket, {}));
        check(receipt.mid == first && receipt.name == "same", "startup receipt changed with replacement");
        const auto old = manager->inspect(first);
        check(old && old->state == ModuleState::Stopped && old->last_exit, "replacement erased old MID");
        stop(first);
        check(manager->inspect("same")->mid == second && manager->has_active_module("same"),
              "stale stop hit replacement");
        stop(second);
        check(manager->inspect("same")->mid == second, "latest completed name");
        check(bool(manager->forget_module(second)), "forget latest");
        check(manager->inspect("same")->mid == first, "older same-name history is independent");
        check(bool(manager->forget_module(first)), "forget first while stop waits");
        detail::ManagerAccess::ControlSnapshot evidence;
        check(bool(detail::ManagerAccess::stop(*manager, first, control::Clock::now() + test_timeout,
                                                &evidence, std::move(stop_pin))) &&
              evidence.mid == first && evidence.last_exit, "accepted stop lost evidence");
        check(!manager->stop_module(first, control::Clock::now() + test_timeout),
              "forgotten MID leaked to a new request");
    } else {
        const auto stable = launch("stable");
        const std::size_t count = mode == "scale" ? 260 : 4;
        for (std::size_t i = 1; i < count; ++i) {
            launch("peer" + std::to_string(i));
        }
        std::cout << "live=" << count << std::endl;
        if (mode == "scale") {
            const auto snapshots = manager->snapshots(false);
            check(snapshots.size() == count &&
                  std::ranges::all_of(snapshots, [](const auto& item) {
                      return item.state == ModuleState::Running && item.pid != 0;
                  }), "not all native peers are running");
            std::vector<double> latency;
            for (const auto& item : snapshots) {
                const auto start = control::Clock::now();
                auto reply = take(manager->command(item.mid, {}, start + test_timeout));
                check(reply.return_code == 42, "missing control response");
                latency.push_back(std::chrono::duration<double, std::micro>(control::Clock::now() - start).count());
            }
            std::ranges::sort(latency);
            std::cout << "commands=" << latency.size() << " median_us=" << latency[latency.size() / 2]
                      << " p99_us=" << latency[latency.size() * 99 / 100] << std::endl;
        } else if (mode == "churn") {
            churn(*manager, type.name);
            check(manager->snapshots().size() == count + 256, "bounded terminal records");
            stop(launch("afterChurn"));
        } else if (mode == "history") {
            constexpr int rejected_starts = 260;
            std::shared_ptr<detail::ManagerAccess::StartTicket> ticket;
            MID oldest{};
            for (int i = 0; i < rejected_starts; ++i) {
                if (i == 252) {
                    std::cout << "verified 252 rejected starts, trying fresh name" << std::endl;
                    stop(launch("fresh"));
                }
                auto mid = take(detail::ManagerAccess::start(*manager, type.name, {"--name", "stable"},
                                                            {}, false, i == 0 ? &ticket : nullptr));
                if (i == 0) {
                    oldest = mid;
                }
                auto outcome = manager->wait_started(mid);
                check(!outcome && outcome.error().is(module_system::ErrorCode::NameExists), "wrong rejection");
                const auto deadline = control::Clock::now() + test_timeout;
                while (manager->inspect(mid)->state != ModuleState::Failed && control::Clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                const auto ended = manager->inspect(mid);
                check(ended && ended->state == ModuleState::Failed && ended->last_exit,
                      "rejected child not reaped");
            }
            check(!manager->inspect(oldest) && manager->snapshots().size() == count + 256,
                  "history capacity must not include active peers");
            auto late = detail::ManagerAccess::wait_for_start(ticket, {});
            check(!late && late.error().is(module_system::ErrorCode::NameExists), "lost rejected start ticket");
        }
        check(bool(manager->command(stable, {}, control::Clock::now() + test_timeout)), "stable peer lost");
    }
    check(bool(manager->wait_shutdown(control::Clock::now() + std::chrono::seconds(45))), "drain all peers");
    check(manager->snapshots(false).empty(), "active peers after drain");
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 3) {
            lifecycle_case(argv[1], argv[2]);
            return 0;
        }
        check(argc == 2, "helper path required");
        test_record_lifetime();
        auto journal_probe = take(detail::Instance::create(vinc::test::instance_name()));
        const auto epochs = journal_probe->journal().parent_path();
        const auto epoch_digits = journal_probe->journal().filename().string().size();
        const auto journal_record = [&](const std::string& name) {
            return epochs / name.substr(1, epoch_digits) / name;
        };
        auto manager = take(vinc::test::create_manager());
        ModuleType type;
        type.name = "helper";

        type.library = std::filesystem::absolute(argv[1]);
        type.policy.max_restarts = 1;
        type.policy.restart_delay = std::chrono::milliseconds(100);
        check(bool(manager->register_module_type(type)), "register child");
        const auto mid = take(manager->start_module(type.name, {"--name", "fault-child"}));
        check(bool(manager->wait_running(mid, control::Clock::now() + test_timeout)), "child ready");
        // Fail a new Module's native create without disturbing the already running peer.
        ModuleType rejected_type = type;
        rejected_type.name = "notification-failure";
        rejected_type.policy.max_restarts = 0;
        check(bool(manager->register_module_type(rejected_type)), "register failure fixture");
        fail_notification = true;
        auto rejected_start = manager->start_module(rejected_type.name, {"--name", "rejected"});
        if (rejected_start) {
            auto rejected_ready = manager->wait_running(*rejected_start, control::Clock::now() + test_timeout);
            check(!rejected_ready, "notification setup failure reached Running");
        }
        // start_module may surface the launch failure directly; inspect retained diagnostics.
        auto snapshots = manager->snapshots();
        bool found_notification_failure = false;
        for (const auto& snapshot : snapshots) {
            if (snapshot.last_failure && snapshot.last_failure->error.is(module_system::ErrorCode::NotificationFailed)) {
                const auto& error = snapshot.last_failure->error;
                check(error.operation == static_cast<std::int32_t>(module_system::ErrorOperation::PrepareNotification),
                      "notification failure operation");
                check(!error.causes().empty() && error.causes().back().domain == ErrorDomain::Osal,
                      "notification failure lost OSAL cause");
                found_notification_failure = true;
            }
        }
        check(found_notification_failure, "missing notification failure diagnostic");
        check(bool(manager->command(mid, {}, control::Clock::now() + test_timeout)),
              "failed notification killed healthy peer");
        {
            std::lock_guard lock(notification_mutex);
            // Failed exclusive create must not unlink a pre-existing endpoint.
            auto preserved = take(osal::NotificationSender::open(rejected_notification));
            check(bool(preserved.notify()), "conflicting notification damaged");
            check(bool(conflicting_notification.close()), "close conflicting receiver");
            (void)osal::NotificationReceiver::unlink_name(rejected_notification);
        }
        for (const auto point : {Point::BeforeSend, Point::AfterSend}) {
            injection = static_cast<int>(point);
            bool threw = false;
            try {
                (void)manager->command(mid, {}, control::Clock::now() + test_timeout);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            check(threw, "allocation checkpoint reached");
            const auto deadline = control::Clock::now() + test_timeout;
            Result<vinc::CommandReply> next = std::unexpected(Error{});
            do {
                next = manager->command(mid, {}, deadline);
                if (next || !next.error().is(module_system::ErrorCode::Busy)) {
                    break;
                }
                std::this_thread::sleep_for(retry_interval);
            } while (control::Clock::now() < deadline);
            check(next && next->return_code == 42, "waiter cleanup and late reply release Busy");
        }
        injection = static_cast<int>(Point::ResponseSaved);
        auto final = manager->command(mid, {}, control::Clock::now() + test_timeout);
        check(exit_confirmed, "exit forced before supervisor continues same tick");
        check(final && final->return_code == 42, "same-tick exit must not discard already received reply");
        const auto restart_deadline = control::Clock::now() + test_timeout;
        std::optional<ModuleSnapshot> restarted;
        do {
            restarted = manager->inspect("fault-child");
            if (restarted && restarted->mid != mid && restarted->state == ModuleState::Running) {
                break;
            }
            std::this_thread::sleep_for(retry_interval);
        } while (control::Clock::now() < restart_deadline);
        check(restarted && restarted->mid != mid && restarted->state == ModuleState::Running,
              "confirmed exit permits restart");
        {
            std::lock_guard lock(notification_mutex);
            check(ready_notifications.size() == 2 && ready_notifications[0] != ready_notifications[1],
                  "restart reused notification name");
            auto old = osal::NotificationReceiver::open(ready_notifications[0]);
            check(!old && old.error().is(osal::ErrorCode::NotFound), "dead generation notification retained");
            auto current = osal::NotificationSender::open(ready_notifications[1]);
            check(bool(current), "Ready closed the Host's notification resource");
        }
        auto next_generation = manager->command(restarted->mid, {"negative"}, restart_deadline);
        check(next_generation && next_generation->return_code == -111, "old reply cannot leak into new generation");
        manager->begin_shutdown();
        check(bool(manager->wait_shutdown(control::Clock::now() + test_timeout)), "complete real child cleanup");
        {
            std::lock_guard lock(notification_mutex);
            check(!std::filesystem::exists(journal_record(rejected_notification)),
                  "failed create retained journal reservation after cleanup");
            for (const auto& name : ready_notifications) {
                check(!std::filesystem::exists(journal_record(name)), "stopped generation retained journal");
                auto reopened = osal::NotificationReceiver::open(name);
                check(!reopened && reopened.error().is(osal::ErrorCode::NotFound),
                      "shutdown retained notification resource");
            }
        }
        // Last case: exhaust this test process's allocator after admission but
        // before recovery. Never restore/reuse identifiers, even in the fixture.
        auto system_manager = take(vinc::test::create_manager());
        detail::SystemModuleOptions system_options;
        system_options.name = "node";
        ModuleType system_type{"helper", std::filesystem::absolute(argv[1]), {}};
        check(bool(detail::ManagerAccess::register_system_module(*system_manager, system_type, system_options)),
              "register system exhaustion fixture");
        const auto system_mid = take(detail::ManagerAccess::start_system_module(
            *system_manager, system_type.name, {"crash-start"}));
        next_mid.store(central_owner);
        const auto exhaustion_deadline = control::Clock::now() + test_timeout;
        std::optional<ModuleSnapshot> exhausted;
        do {
            exhausted = system_manager->inspect("node");
            if (exhausted && exhausted->state == ModuleState::Failed) {
                break;
            }
            std::this_thread::sleep_for(retry_interval);
        } while (control::Clock::now() < exhaustion_deadline);
        check(exhausted && exhausted->state == ModuleState::Failed && exhausted->mid == system_mid,
              "MID exhaustion stops retries without inventing an identity");
        check(exhausted->restart_failure && exhausted->restart_failure->is(module_system::ErrorCode::MidExhausted),
              "retain restart-admission failure separately");
        check(exhausted->last_failure && !exhausted->last_failure->error.is(module_system::ErrorCode::MidExhausted),
              "retain original process fault");
        check(!exhausted->next_restart, "permanent admission failure has no retry deadline");
        system_manager->begin_shutdown();
        check(bool(system_manager->wait_shutdown(control::Clock::now() + test_timeout)),
              "shutdown after MID exhaustion");
        std::cout << "manager fault tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
