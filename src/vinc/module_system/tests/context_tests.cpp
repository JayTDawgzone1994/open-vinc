#include "../../../../tests/support/manager.hpp"
#include <vinc/module/host/module_manager.hpp>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace vinc;
using namespace std::chrono_literals;
namespace {
constexpr auto test_deadline = 12s;
constexpr auto observation_interval = 10ms;
constexpr auto stop_grace = 700ms;
constexpr auto restart_delay = 100ms;
constexpr auto request_timeout = 2s;

void check(bool condition, const char* text) {
    if (!condition) {
        throw std::runtime_error(text);
    }
}

template <class T>
T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    return std::move(*result);
}

void take(Result<void> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}

// Observe the child without sending a command that might wake its pump.
// OutputHub may split a marker across reads.
void await_marker(output_hub::Subscription& output, std::string_view marker) {
    const auto deadline = control::Clock::now() + test_deadline;
    std::string received;
    while (control::Clock::now() < deadline) {
        for (const auto& event : output.take().events) {
            received += event->bytes;
            std::cout << event->bytes;
        }
        if (received.contains(marker)) {
            return;
        }
        std::this_thread::sleep_for(observation_interval);
    }

    throw std::runtime_error("timeout waiting for " + std::string(marker));
}

void test_case(const std::filesystem::path& plugin, const std::string& mode, bool success, bool stop) {
    auto manager = take(vinc::test::create_manager());
    const bool capacity = mode.starts_with("capacity");
    const bool hot = mode.starts_with("readiness-hot-");
    const bool collect_output = capacity || mode.starts_with("readiness-");
    const bool churn = mode.starts_with("churn-");
    const bool turnover = mode.starts_with("turnover-") || churn;
    output_hub::Subscription output;
    if (collect_output || turnover) {
        output = take(manager->output_hub().subscribe());
    }
    ModuleType type{"contextTest", plugin, {}};
    // A successful lifecycle case must expose its first fault, not retry it away.
    // Dedicated failure cases below still exercise the one-restart policy.
    type.policy.max_restarts = success ? 0 : 1;
    type.policy.restart_delay = restart_delay;
    type.policy.stop_timeout = stop_grace;
    take(manager->register_module_type(type));
    auto mid = take(manager->start_module(type.name, {mode}));
    if (stop) {
        take(manager->wait_started(mid));
        if (hot) {
            await_marker(output, "hot-peer-ready");
            check(take(manager->command(mid, {}, control::Clock::now() + request_timeout)).return_code == 42,
                  "hot Topic blocked Shell command");
            await_marker(output, "hot-callback-held");
        } else if (turnover) {
            constexpr auto scale_deadline = 240s;
            constexpr auto churn_deadline = 45s;
            const auto churn_limit = mode.ends_with("-scale") ? scale_deadline : churn_deadline;
            const auto until = control::Clock::now() + (churn ? churn_limit : test_deadline);
            int reply = 0;
            while (reply >= 0 && reply != 42 && control::Clock::now() < until) {
                reply = take(manager->command(mid, {}, until)).return_code;
                if (churn && reply != 42) {
                    std::this_thread::sleep_for(observation_interval);
                }
            }
            if (churn && reply != 42) {
                for (const auto& event : output.take().events) {
                    std::cerr << event->bytes;
                }
                check(reply >= 0, "subscriber churn failed");
            }
            check(reply == 42, "replacement delivery timeout");
        } else if (mode != "callback-stall") {
            check(take(manager->command("contextNode", {}, control::Clock::now() + request_timeout)).return_code == 42,
                  "pump dispatches command on caller thread");
        } else {
            std::this_thread::sleep_for(stop_grace);
        }

        take(manager->stop_module("contextNode", control::Clock::now() + test_deadline));
    }

    constexpr auto capacity_deadline = 90s;
    const auto deadline = control::Clock::now() + (capacity ? capacity_deadline : test_deadline);
    std::optional<ModuleSnapshot> final;
    while (control::Clock::now() < deadline) {
        auto snapshots = manager->snapshots();
        if (!snapshots.empty()) {
            final = snapshots.front();
            if (final->state == ModuleState::Stopped || final->state == ModuleState::Failed) {
                break;
            }
        }

        std::this_thread::sleep_for(observation_interval);
    }

    if (collect_output || turnover) {
        for (const auto& event : output.take().events) {
            std::cout << event->bytes;
        }
    }

    check(final.has_value(), "retain completed record");
    const bool abnormal_completion = (!stop || hot) && (!final->last_exit ||
        final->last_exit->kind != osal::ExitKind::Code || final->last_exit->value != 0);
    if (success && (final->last_failure || final->cleanup_failure || final->restarts != 0 ||
                    final->mid != mid || final->state != ModuleState::Stopped || abnormal_completion)) {
        // Report the retained generation before wait_started rejects an old MID;
        // otherwise a restart can hide the original failure behind ModuleNotFound.
        std::cerr << "case=" << mode << " requested_mid=" << mid
                  << " retained_mid=" << final->mid << " restarts=" << final->restarts
                  << " state=" << static_cast<int>(final->state) << '\n';
        if (final->last_exit) {
            std::cerr << "exit_kind=" << static_cast<int>(final->last_exit->kind)
                      << " exit_value=" << final->last_exit->value << '\n';
        }
        if (final->last_failure) {
            std::cerr << "primary_mid=" << final->last_failure->mid
                      << " primary=" << error_to_string(final->last_failure->error) << '\n';
        }
        if (final->cleanup_failure) {
            std::cerr << "cleanup=" << error_to_string(final->cleanup_failure->error) << '\n';
        }
    }
    if (success) {
        check(final->mid == mid && final->state == ModuleState::Stopped && final->restarts == 0,
              "first generation must complete without restart; inspect diagnostics above");
        if (!stop || turnover || hot) {
            check(!final->last_failure && !final->cleanup_failure,
                  "successful completion cannot retain a primary or cleanup fault");
            check(final->last_exit && final->last_exit->kind == osal::ExitKind::Code &&
                  final->last_exit->value == 0, "normal completion confirms OS exit");
        }
        if (!stop) {
            take(manager->wait_started(mid));
            auto running = manager->wait_running(mid, control::Clock::now() + request_timeout);
            check(!running && running.error().is(module_system::ErrorCode::NotRunning),
                  "finished task proves startup but is not currently running");
        }

        if (final->last_failure) {
            std::cerr << error_to_string(final->last_failure->error) << '\n';
        }
    } else {
        check(final->state == ModuleState::Failed && final->restarts == 1, "failed generation follows retry budget");
        check(final->last_failure.has_value() || final->cleanup_failure.has_value(), "retain failure diagnostic");
        if (mode == "callback-error" || mode == "image-error" || mode == "loan-error") {
            check(final->last_failure && final->last_failure->error.is(module_system::ErrorCode::HookException) &&
                  final->last_failure->error.is_operation(module_system::ErrorOperation::SubscriptionCallback),
                  "callback exception retains its specific diagnostic");
        }
    }

    manager->begin_shutdown();
    take(manager->wait_shutdown(control::Clock::now() + test_deadline));
    std::cout << mode << " passed\n";
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[2]) == "dedicated") {
            test_case(argv[1], "loan-batch", true, false);
            test_case(argv[1], "loan-clear", true, false);
            test_case(argv[1], "loan-error", false, false);
            return 0;
        }

        if (argc == 3 && (std::string_view(argv[2]).starts_with("churn-") ||
                          std::string_view(argv[2]).starts_with("readiness-hot-"))) {
            test_case(argv[1], argv[2], true, true);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[2]) == "turnover") {
            test_case(argv[1], "turnover-same", true, true);
            test_case(argv[1], "turnover-different", true, true);
            return 0;
        }
        if (argc == 3 && (std::string_view(argv[2]).starts_with("readiness-") ||
                          std::string_view(argv[2]) == "capacity" ||
                          std::string_view(argv[2]) == "capacity-active")) {
            test_case(argv[1], argv[2], true, false);
            return 0;
        }

        check(argc == 2, "plugin argument");
        for (const auto* mode : {"finish", "batch", "loss", "cancel", "topology", "new-only", "image-batch", "image-new-only", "image-loss", "image-oversized", "image-cancel"}) {
            test_case(argv[1], mode, true, false);
        }

        for (const auto* mode : {"error", "exit-zero", "cleanup-error", "cleanup-stall", "callback-error", "image-error"}) {
            test_case(argv[1], mode, false, false);
        }

        for (const auto* mode : {"loop", "worker", "wait-loop", "callback-stall"}) {
            test_case(argv[1], mode, true, true);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
