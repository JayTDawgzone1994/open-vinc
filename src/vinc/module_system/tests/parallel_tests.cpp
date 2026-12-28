#include "../../../../tests/support/manager.hpp"
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
constexpr auto test_timeout = 12s;
constexpr auto command_timeout = 2s;
constexpr auto observation_interval = 10ms;
constexpr std::int32_t completed_reply = 42;

template<class T>
auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

void report_command_failure(ModuleManager& manager, MID mid, output_hub::Subscription& output) {
    // A failed command may only be the first symptom seen by the
    // parent. Collect the child's assertion and retained exit cause.
    manager.begin_shutdown();
    auto stopped = manager.wait_shutdown(control::Clock::now() + test_timeout);
    if (!stopped) {
        std::cerr << "shutdown=" << error_to_string(stopped.error()) << '\n';
    }
    for (const auto& event : output.take().events) {
        std::cerr << event->bytes;
    }
    if (const auto record = manager.inspect(mid)) {
        std::cerr << "MID=" << record->mid << " state=" << static_cast<int>(record->state) << '\n';
        if (record->last_failure) {
            std::cerr << "primary=" << error_to_string(record->last_failure->error) << '\n';
        }
        if (record->cleanup_failure) {
            std::cerr << "cleanup=" << error_to_string(record->cleanup_failure->error) << '\n';
        }
        if (record->last_exit) {
            std::cerr << "exit_kind=" << static_cast<int>(record->last_exit->kind)
                      << " exit_value=" << record->last_exit->value << '\n';
        }
    }
}
}
int main(int argc, char** argv) {
    try {
        if (argc != 2 && argc != 3) {
            throw std::runtime_error("parallel Plugin argument required");
        }
        auto manager = take(vinc::test::create_manager());
        auto output = take(manager->output_hub().subscribe());
        ModuleType type{"parallelTest", argv[1], {}};
        type.policy.max_restarts = 0;
        take(manager->register_module_type(type));
        auto mid = take(manager->start_module(type.name, argc == 3 ? std::vector<std::string>{"images"} : std::vector<std::string>{}));
        take(manager->wait_running(mid, control::Clock::now() + test_timeout));
        bool completed = false;
        const auto deadline = control::Clock::now() + test_timeout;
        while (control::Clock::now() < deadline) {
            auto reply = manager->command(mid, {}, control::Clock::now() + command_timeout);
            if (!reply) {
                report_command_failure(*manager, mid, output);
                throw std::runtime_error(error_to_string(reply.error()));
            }
            if (reply->return_code == completed_reply) {
                completed = true;
                break;
            }
            std::this_thread::sleep_for(observation_interval);
        }
        if (!completed) {
            throw std::runtime_error("parallel callback completion timed out");
        }
        take(manager->stop_module("parallelNode", control::Clock::now() + test_timeout));
        for (const auto& snapshot : manager->snapshots()) {
            if (snapshot.state != ModuleState::Stopped || snapshot.last_failure || snapshot.cleanup_failure) {
                throw std::runtime_error("parallel Module failed during shutdown");
            }
        }
        manager->begin_shutdown();
        take(manager->wait_shutdown(control::Clock::now() + test_timeout));
        std::cout << "Parallel Context through real Plugin passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
