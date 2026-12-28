#include "../../../../tests/support/manager.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
constexpr auto observation_limit = 10s;
constexpr auto stop_grace = 2s;
constexpr auto poll_interval = 5ms;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class T> auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

template<class Predicate> void until(Predicate ready, const char* reason) {
    const auto deadline = control::Clock::now() + observation_limit;
    while (!ready()) {
        check(control::Clock::now() < deadline, reason);
        std::this_thread::sleep_for(poll_interval);
    }
}

void exercise(ModuleManager& manager, const std::filesystem::path& plugin) {
    ModuleType type{"dedicatedPeer", plugin, {}};
    type.policy.max_restarts = 0;
    type.policy.stop_timeout = stop_grace;
    take(manager.register_module_type(type));
    auto start = [&](const char* name) {
        const auto mid = take(manager.start_module(type.name, {name}));
        take(manager.wait_running(mid, control::Clock::now() + observation_limit));
        return mid;
    };
    auto ask = [&](MID mid, const char* command) {
        return take(manager.command(mid, {command}, control::Clock::now() + observation_limit)).return_code;
    };
    auto stop = [&](MID mid) {
        take(manager.stop_module(mid, control::Clock::now() + observation_limit));
        const auto record = manager.inspect(mid);
        check(record && record->last_exit && !record->last_failure && !record->cleanup_failure &&
              record->last_exit->kind == osal::ExitKind::Code && record->last_exit->value == 0,
              "expected a clean process exit");
    };

    const auto front = start("front");
    const auto rear = start("rear");
    const auto stalled = start("reader");
    check(ask(front, "1") == 1, "first frame not published");
    until([&] { return ask(stalled, "holding") == 1; }, "first loan not admitted");
    check(ask(rear, "1") == 1, "rear frame not published");
    check(ask(stalled, "check-control") == 1, "Shell command stalled during loan");
    until([&] { return ask(stalled, "progress") == 1; }, "rear, Param or RPC stalled during loan");
    check(ask(front, "2") == 1 && ask(front, "3") == 0, "active Reader did not protect the first slot");

    // Let the Manager start stopping without waiting for the blocked worker.
    // Timing out this call or sending Stop must not clear its Reader token.
    const auto requested = manager.stop_module(stalled, control::Clock::now());
    check(!requested && requested.error().is(module_system::ErrorCode::Timeout), "expected pending shutdown");
    auto stopping = [&] {
        const auto snapshot = manager.inspect(stalled);
        return snapshot && snapshot->state == ModuleState::Stopping && !snapshot->last_exit;
    };
    until(stopping, "failed to observe active callback during stop");
    check(ask(front, "3") == 0 && stopping(), "slot reused before confirmed Reader death");
    take(manager.stop_module(stalled, control::Clock::now() + observation_limit));
    const auto dead = manager.inspect(stalled);
    check(dead && dead->last_exit &&
          (dead->last_exit->kind != osal::ExitKind::Code || dead->last_exit->value != 0),
          "stalled Reader did not terminate abnormally");
    check(ask(front, "3") == 1 && ask(front, "timeouts") == 2, "dead Reader token was not reclaimed");

    // The new Reader must ignore historical samples and retain the original
    // mapping until its callback returns, even across writer replacement.
    const auto reader = start("reader");
    check(reader != stalled && ask(front, "1") == 1, "Reader did not restart cleanly");
    until([&] { return ask(reader, "holding") == 1; }, "replacement Reader did not borrow");
    stop(front);
    const auto replacement = start("front");
    check(replacement != front && ask(replacement, "4") == 1, "Publisher did not restart cleanly");
    check(ask(reader, "completed") == 0, "new generation bypassed an active callback");
    check(ask(reader, "release") == 1, "reader gate not released");
    until([&] { return ask(reader, "completed") == 2; }, "replacement frame was not delivered");
    stop(reader);
    stop(replacement);
    stop(rear);
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 2, "dedicated lifecycle Plugin path required");
        auto manager = take(test::create_manager());
        auto output = take(manager->output_hub().subscribe());
        try {
            exercise(*manager, argv[1]);
        } catch (...) {
            manager->begin_shutdown();
            (void)manager->wait_shutdown(control::Clock::now() + observation_limit);
            for (const auto& event : output.take().events) {
                std::cerr << event->bytes;
            }
            throw;
        }
        manager->begin_shutdown();
        take(manager->wait_shutdown(control::Clock::now() + observation_limit));
        std::cout << "Dedicated Reader death, parallel progress and writer replacement passed\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
