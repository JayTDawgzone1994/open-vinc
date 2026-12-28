#include "../../../../../tests/support/manager.hpp"
#include <vinc/bag/bag.hpp>
#include <vinc/config.hpp>
#include <vinc/module/host/python_modules.hpp>
#include <vinc/osal/path.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
constexpr auto test_timeout = 15s;
constexpr auto stop_grace = 3s;
constexpr auto observation_interval = 5ms;

void check(bool value, const char* reason) {
    if (!value) {
        throw std::runtime_error(reason);
    }
}

template<class T>
auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

template<class Predicate>
void until(Predicate ready) {
    const auto deadline = control::Clock::now() + test_timeout;
    while (!ready() && control::Clock::now() < deadline) {
        std::this_thread::sleep_for(observation_interval);
    }
    check(ready(), "Python parallel test observation timed out");
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        path = std::filesystem::canonical(std::filesystem::temp_directory_path()) /
            ("vinc_py_parallel_" + std::to_string(std::random_device{}()));
        check(std::filesystem::create_directory(path), "unique Python test directory");
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

struct OutputOnExit {
    output_hub::Subscription& output;
    ~OutputOnExit() {
        for (const auto& event : output.take().events) {
            std::cout << event->bytes;
        }
    }
};

void finish_recording(ModuleManager& manager, MID recorder, const std::filesystem::path& path,
                      std::uint64_t samples) {
    constexpr std::size_t sources = 2;
    const auto expected = sources * samples;
    // A Python callback completing does not imply that Recorder has pumped
    // the same image. Wait for the database commit before withdrawing demand.
    until([&] {
        auto info = bag::inspect(path);
        return info && info->counters.written >= expected;
    });
    check(take(manager.command(recorder, {"finish"}, control::Clock::now() + test_timeout)).return_code == 0,
          "Recorder finish failed");
    until([&] {
        auto info = bag::inspect(path);
        return info && info->completed;
    });
    const auto info = take(bag::inspect(path));
    check(info.counters.received == expected && info.counters.written == expected &&
          !info.counters.bus_lost && !info.counters.queue_dropped && !info.counters.oversized,
          "unexpected recording counts or loss");
    check(info.topics.size() == sources && info.sources.size() == sources, "wrong recording coverage");
    for (const auto* name : {"pythonNode", "nativeNode"}) {
        check(std::ranges::any_of(info.sources, [&](const auto& source) {
            return source.publisher == name && source.records == samples;
        }), "missing publisher or wrong sample count");
    }
    take(manager.stop_module(recorder, control::Clock::now() + test_timeout));
    const auto record = manager.inspect(recorder);
    check(record && record->state == ModuleState::Stopped && !record->last_failure &&
          !record->cleanup_failure && record->last_exit && record->last_exit->kind == osal::ExitKind::Code &&
          record->last_exit->value == 0, "Recorder shutdown failed");
    std::cout << "Recorder verified " << expected << " records from Python and native Publishers\n";
}

void run(const std::filesystem::path& python, const std::filesystem::path& bootstrap,
         const std::filesystem::path& fixtures, const std::filesystem::path& peer,
         const std::string& entry, const std::string& mode, const std::filesystem::path& recorder_plugin = {}) {
    std::cout << "Python parallel " << entry << '/' << mode << std::endl;
    Directory directory;
    // Directory cleanup follows actual Manager shutdown, also on assertion unwind.
    auto manager = take(test::create_manager());
    auto output = take(manager->output_hub().subscribe());
    OutputOnExit diagnostics{output};
    take(detail::ManagerAccess::configure_params(*manager, directory.path));
    // The native echo uses defaults. Retain the entire finite fixture burst;
    // overwrite loss is a separate Bus contract, not a scheduler-order assertion.
    take(detail::ManagerAccess::param_command(*manager, {"set", "vinc.pub_default_slots", "16"}));
    take(manager->register_module_type(ModuleType{"nativePeer", peer, {}}));
    auto native_mid = take(manager->start_module("nativePeer", {}));
    take(manager->wait_started(native_mid));

    ModuleType type;
    type.name = "parallelPython";
    type.python = PythonLaunch{fixtures / ("parallel_" + entry + ".py"), bootstrap, python};
    type.policy.max_restarts = 0;
    type.policy.stop_timeout = stop_grace;
    take(manager->register_module_type(type));
    std::vector<std::string> args{"--name", "pythonNode", mode, take(osal::path_to_utf8(directory.path))};
    if (mode == "rescan") {
        args.push_back(std::to_string(config::module_topic_scan_batch_size));
    }
    auto mid = take(manager->start_module(type.name, std::move(args)));

    auto snapshot = [&] {
        auto record = manager->inspect(mid);
        check(record.has_value(), "missing Python Module");
        return *record;
    };
    auto fail_early = [&] {
        const auto record = snapshot();
        if (record.last_failure) {
            for (const auto& event : output.take().events) {
                std::cerr << event->bytes;
            }
            throw std::runtime_error(error_to_string(record.last_failure->error));
        }
    };
    if (mode == "normal" || mode == "rescan" || mode == "idle") {
        take(manager->wait_started(mid));
        if (mode == "rescan") {
            std::int32_t samples = 0;
            until([&] {
                fail_early();
                samples = take(manager->command(mid, {"warm"}, control::Clock::now() + test_timeout)).return_code;
                return samples > 0;
            });
            auto path = directory.path / "recording";
            take(manager->register_module_type(ModuleType{"bagRecorder", recorder_plugin, {}}));
            auto recorder = take(manager->start_module("bagRecorder", {"record", take(osal::path_to_utf8(path)),
                "--topic", "parallel/second", "--topic", "python/reply"}));
            take(manager->wait_started(recorder));
            until([&] {
                fail_early();
                return take(manager->command(mid, {"record"}, control::Clock::now() + test_timeout)).return_code == 42;
            });
            finish_recording(*manager, recorder, path, static_cast<std::uint64_t>(samples));
        } else if (mode == "normal") {
            until([&] {
                fail_early();
                return take(manager->command(mid, {"check"}, control::Clock::now() + test_timeout)).return_code == 42;
            });
        }
        take(manager->stop_module(mid, control::Clock::now() + test_timeout));
    } else if (mode != "invalid") {
        until([&] {
            fail_early();
            return std::filesystem::exists(directory.path / "entered");
        });
        until([&] { return snapshot().state == ModuleState::Stopping; });
        check(!std::filesystem::exists(directory.path / "stop_entered"), "on_stop preceded Python callback");
        if (mode != "stall") {
            std::ofstream release(directory.path / "release");
            release << "ready\n";
            check(bool(release), "release Python callback");
        }
    }
    until([&] {
        const auto state = snapshot().state;
        return state == ModuleState::Stopped || state == ModuleState::Failed;
    });
    const auto final = snapshot();
    for (const auto& event : output.take().events) {
        std::cout << event->bytes;
    }
    if (final.last_failure) {
        std::cout << error_to_string(final.last_failure->error) << '\n';
    }
    check(final.last_exit.has_value(), "Python exit was not observed");
    if (mode == "fault") {
        check(final.last_failure && final.last_failure->error.is(module_system::ErrorCode::HookException) &&
              final.last_failure->error.is_operation(module_system::ErrorOperation::SubscriptionCallback),
              "Python callback fault lost in drain");
    } else if (mode == "invalid") {
        check(final.last_failure && final.last_failure->error.is(module_system::ErrorCode::HookFailed) &&
              final.last_failure->error.is_operation(module_system::ErrorOperation::MainHook),
              "invalid Python worker count was not rejected");
        const auto causes = final.last_failure->error.causes();
        const Error expected{module_system::ErrorCode::InvalidArgument, module_system::ErrorOperation::Pump};
        check(!causes.empty() && causes.front() == expected.record(), "invalid options lost their pump cause");
    } else if (mode == "stall") {
        check(!std::filesystem::exists(directory.path / "stop_entered"), "stalled callback reached cleanup");
        const bool deadline = final.cleanup_failure &&
            final.cleanup_failure->error.is(module_system::ErrorCode::StopDeadlineExpired);
        const bool exited = final.last_failure && final.last_failure->error.is(module_system::ErrorCode::ProcessExited);
        check(deadline || exited, "missing stop deadline diagnostic");
        check(final.last_exit->kind != osal::ExitKind::Code || final.last_exit->value != 0, "false normal exit");
    } else {
        check(final.state == ModuleState::Stopped && !final.last_failure && !final.cleanup_failure,
              "Python normal drain failed");
        check(final.last_exit->kind == osal::ExitKind::Code && final.last_exit->value == 0, "Python exit code");
        check(std::filesystem::exists(directory.path / "cleaned"), "Python on_stop did not finish");
        check(std::filesystem::exists(directory.path / "destroyed"), "Python callback cycles were not released");
    }
    check(manager->inspect(native_mid)->state == ModuleState::Running, "Python affected unrelated native Module");
    manager->begin_shutdown();
    take(manager->wait_shutdown(control::Clock::now() + test_timeout));
}

void examples(const std::filesystem::path& python, const std::filesystem::path& bootstrap,
              const std::filesystem::path& plugin, const std::filesystem::path& script) {
    Directory directory;
    auto manager = take(test::create_manager());
    auto output = take(manager->output_hub().subscribe());
    OutputOnExit diagnostics{output};
    take(detail::ManagerAccess::configure_params(*manager, directory.path));
    take(detail::ManagerAccess::param_command(*manager, {"set", "vinc.pub_default_slots", "16"}));
    take(manager->register_module_type(ModuleType{"parallelExample", plugin, {}}));
    ModuleType type;
    type.name = "parallelPython";
    type.python = PythonLaunch{script, bootstrap, python};
    take(manager->register_module_type(type));
    auto native = take(manager->start_module("parallelExample", {}));
    auto interpreted = take(manager->start_module(type.name, {"--name", "parallelPy"}));
    take(manager->wait_started(native));
    take(manager->wait_started(interpreted));
    take(detail::ManagerAccess::param_command(*manager, {"set", "parallelCpp.gain", "3"}));
    take(detail::ManagerAccess::param_command(*manager, {"set", "parallelPy.gain", "3"}));

    // Parameter updates and Topics may overlap; this checks safe delivery, not
    // an atomic configuration/publication boundary that the SDK never promises.
    for (const auto mid : {native, interpreted}) {
        take(manager->command(mid, {"send"}, control::Clock::now() + test_timeout));
    }
    std::string captured;
    until([&] {
        for (const auto mid : {native, interpreted}) {
            check(take(manager->command(mid, {"status"}, control::Clock::now() + test_timeout)).return_code == 0,
                  "example status failed");
        }
        for (const auto& event : output.take().events) {
            captured += event->bytes;
        }
        return captured.find("parallelCpp received=4") != std::string::npos &&
            captured.find("parallelPy received=4") != std::string::npos;
    });
    std::cout << captured;
    manager->begin_shutdown();
    take(manager->wait_shutdown(control::Clock::now() + test_timeout));
    for (const auto mid : {native, interpreted}) {
        auto final = manager->inspect(mid);
        check(final && final->state == ModuleState::Stopped && !final->last_failure && !final->cleanup_failure,
              "tutorial Module failed during shutdown");
    }
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 6 || argc == 7, "expected python/bootstrap/fixtures/peer and recorder or examples");
        const auto python = std::filesystem::absolute(argv[1]);
        const auto bootstrap = std::filesystem::absolute(argv[2]);
        const auto fixtures = std::filesystem::absolute(argv[3]);
        const auto peer = std::filesystem::absolute(argv[4]);
        if (argc == 6) {
            for (const auto* entry : {"framework", "manual"}) {
                run(python, bootstrap, fixtures, peer, entry, "rescan", std::filesystem::absolute(argv[5]));
            }
            return 0;
        }
        for (const auto* entry : {"framework", "manual"}) {
            run(python, bootstrap, fixtures, peer, entry, "normal");
            run(python, bootstrap, fixtures, peer, entry, "idle");
        }
        for (const auto* mode : {"return", "fault", "stall"}) {
            run(python, bootstrap, fixtures, peer, "manual", mode);
        }
        run(python, bootstrap, fixtures, peer, "invalid", "invalid");
        examples(python, bootstrap, std::filesystem::absolute(argv[5]), std::filesystem::absolute(argv[6]));
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
