#include "../../../../tests/support/manager.hpp"
// Run Shell against real module helpers while feeding controlled terminal input.
// Verify responsive commands, late replies and shutdown that waits for actual child exit.

#include <vinc/time.hpp>
#include "input_pipe.hpp"
#include <vinc/osal/terminal.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/shell/detail/shell.hpp>
#include <vinc/shell/detail/tcl_runtime.hpp>
#include <vinc/shell/detail/command_router.hpp>
#include <atomic>
#include <filesystem>
#include <future>
#include <iostream>
#include <sstream>
#include <thread>
using namespace vinc;
using namespace std::chrono_literals;

namespace {
// Test timing budgets and observation delays; chrono suffixes specify the units.
constexpr auto partial_input_observation_delay = 150ms;
constexpr auto crash_command_timeout = 2s;
constexpr auto restart_shutdown_timeout = 5s;
constexpr auto slow_command_timeout = 30ms;
constexpr auto command_probe_timeout = 1s;
constexpr auto shutdown_timeout_probe = 20ms;
constexpr auto shutdown_completion_timeout = 4s;
constexpr auto interrupt_input_settle_delay = 100ms;
} // namespace

template <class T> T checked_value(vinc::Result<T> result) {
    if (!result) {
        throw std::runtime_error(vinc::error_to_string(result.error()));
    }
    return std::move(*result);
}

template <class T> void check(const vinc::Result<T>& result, const char* message) {
    if (!result) {
        throw std::runtime_error(std::string(message) + ": " + vinc::error_to_string(result.error()));
    }
}

void check(bool value, const char* message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}

// Bound asynchronous fixture polling so a failed scenario cannot hang CTest.
constexpr auto fixture_wait_timeout = 5s;
constexpr auto fixture_poll_interval = 10ms;

template <class Predicate> bool eventually(Predicate predicate) {
    const auto end = control::Clock::now() + fixture_wait_timeout;
    do {
        if (predicate()) {
            return true;
        }

        std::this_thread::sleep_for(fixture_poll_interval);
    } while (control::Clock::now() < end);
    return false;
}

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    // char may read UTF-8 char8_t object bytes; copy while the owning string remains alive.
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

struct Workspace {
    const std::filesystem::path root = std::filesystem::absolute(std::filesystem::current_path());
    std::filesystem::path path =
        root / ("shell-test-" + std::to_string(control::Clock::now().time_since_epoch().count()));

    Workspace() {
        check(std::filesystem::create_directory(path), "create test directory");
    }

    ~Workspace() {
        if (path.parent_path() == root) {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    }
};

void register_helper(ModuleManager& manager, const std::filesystem::path& executable) {
    ModulePolicy policy;
    policy.heartbeat_interval = 80ms;
    policy.heartbeat_timeout = 1200ms;
    policy.startup_timeout = 5s;
    policy.stop_timeout = 1500ms;
    check(bool(manager.register_module_type({"shellHelper", executable, policy})), "register helper");
}

std::string start(ModuleManager& manager, const Workspace& files, const std::string& mode,
                  const std::string& module_name = "node") {
    auto name = manager.start_module("shellHelper", {"--name", module_name, mode, utf8(files.path)});
    check(bool(name), "start helper");
    check(bool(manager.wait_started(*name)), "wait helper ready");
    return manager.inspect(*name)->name;
}

void test_output_and_prompt(const std::filesystem::path& executable) {
    Workspace files;
    auto manager_owner = vinc::test::create_manager();
    if (!manager_owner) {
        throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
    }
    auto& manager = **manager_owner;
    register_helper(manager, executable);
    InputPipe input;
    std::ostringstream output;
    auto shell_owner = checked_value(vinc::Shell::create(manager, output));
    auto& shell = *shell_owner;
    const auto module = start(manager, files, "output");
    std::atomic<bool> feeder_ok{true};
    std::jthread feeder([&] {
        try {
            input.send(module + " output\n");
            check(eventually([&] {
                      return std::filesystem::exists(files.path / (module + ".output"));
                  }),
                  "output command executed");
            // Leave an incomplete command while module output arrives.
            input.send("hel");
            std::this_thread::sleep_for(partial_input_observation_delay);
            input.send("p\nexit\n");
        } catch (...) {
            feeder_ok = false;
            input.end();
        }
    });
    check(shell.run(), "Shell run");
    feeder.join();
    check(feeder_ok, "output feeder");
    const auto text = output.str();
    check(text.find("startup-output") != std::string::npos && text.find("startup-error") != std::string::npos,
          "startup stdout/stderr not routed to Shell");
    check(text.find("command-output\\x1B[2J") != std::string::npos && text.find('\x1b') == std::string::npos,
          "module ANSI was executed or output lost");
    check(text.find("[Modules]") != std::string::npos, "module output corrupted incomplete command");
    const auto tail = text.find("stop-tail-without-newline");
    check(tail != std::string::npos && tail < text.find("All module processes exited;"),
          "shutdown lost or reordered output tail");
    check(manager.output_hub().stats().active_captures == 0, "shutdown retained captures");
}

void test_restart_output_generation(const std::filesystem::path& executable) {
    Workspace files;
    auto manager_owner = vinc::test::create_manager();
    if (!manager_owner) {
        throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
    }
    auto& manager = **manager_owner;
    ModulePolicy policy;
    policy.heartbeat_interval = 80ms;
    policy.heartbeat_timeout = 1200ms;
    policy.max_restarts = 1;
    policy.restart_delay = 100ms;
    check(bool(manager.register_module_type({"shellHelper", executable, policy})),
          "register restart helper");
    auto destination = manager.output_hub().subscribe();
    check(bool(destination), "restart output subscriber");
    const auto module = start(manager, files, "output");
    const auto first = manager.inspect(module)->generation;
    (void)manager.command(module, {"crash-output"}, control::Clock::now() + crash_command_timeout);
    check(eventually([&] {
              auto snapshot = manager.inspect(module);
              return snapshot && snapshot->generation != first && snapshot->state == ModuleState::Running;
          }),
          "restart became ready");
    const auto second = manager.inspect(module)->generation;
    check(bool(manager.wait_shutdown(control::Clock::now() + restart_shutdown_timeout)),
          "restart output shutdown");
    auto batch = destination->take(128);
    std::string first_bytes;
    std::string second_bytes;
    for (const auto& event : batch.events) {
        if (event->source->stream != output_hub::Stream::Stdout) {
            continue;
        }

        if (event->source->generation == first) {
            first_bytes += event->bytes;
        }

        if (event->source->generation == second) {
            second_bytes += event->bytes;
        }
    }

    check(first_bytes.find("startup-output") != std::string::npos &&
              first_bytes.find("crash-output") != std::string::npos &&
              second_bytes.find("startup-output") != std::string::npos,
          "restart output generation association");
}

void test_terminal_failure_waits_for_process(const std::filesystem::path& executable) {
    Workspace files;
    auto manager = checked_value(vinc::test::create_manager());
    register_helper(*manager, executable);
    const auto module = start(*manager, files, "normal");
    InputPipe input;
    auto occupied_terminal = checked_value(osal::Terminal::open());
    std::ostringstream output;
    auto shell = checked_value(Shell::create(*manager, output));
    const auto result = shell->run();
    check(!result && result.error().is(shell::ErrorCode::TerminalFailed) &&
              result.error().operation == static_cast<std::int32_t>(shell::ErrorOperation::OpenTerminal) &&
              !result.error().causes().empty() && result.error().causes().front().domain == ErrorDomain::Osal,
          "terminal acquisition failure retains the OSAL cause");
    const auto snapshot = manager->inspect(module);
    check(snapshot && snapshot->last_exit.has_value() &&
              std::filesystem::exists(files.path / (module + ".stopped")),
          "run returns failure only after the owned process exits");
}

void test_command_timeout_and_shutdown(const std::filesystem::path& executable) {
    Workspace files;
    auto manager_owner = vinc::test::create_manager();
    if (!manager_owner) {
        throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
    }
    auto& manager = **manager_owner;
    register_helper(manager, executable);
    const auto module = start(manager, files, "slow-stop");
    shell::CommandRouter router(manager);
    check(router.initialize(), "initialize router");
    auto parsed = shell::parse_line(module + R"( check "中文 空白" "" "D:\Some Folder\a.txt")");
    check(parsed && router.execute(parsed->arguments).has_value() &&
              std::filesystem::exists(files.path / (module + ".checked")),
          "quoted arguments arrive unchanged at remote hook");
    check(checked_value(router.complete(module + " ")).choices == std::vector<std::string>{"alpha", "beta"},
          "remote parameter completion");
    const auto data = checked_value(router.execute({module, "structured"}));
    check(data.code == 0 && data.message == R"({"sensor": {"notes": ["\u001b", true, null]}})",
          "render nested fields without terminal escapes");
    const auto nonzero = checked_value(router.execute({module, "structured", "fail"}));
    check(nonzero.code == 17 && nonzero.message.find("sensor") != std::string::npos,
          "nonzero application reply retains status and data");
    auto oversized = router.execute({module, "oversized"});
    check(!oversized && oversized.error().is(shell::ErrorCode::OutcomeUnknown),
          "unencodable reply is not success");
    auto timed = manager.command(module, {"slow"}, control::Clock::now() + slow_command_timeout);
    check(!timed && timed.error().is(vinc::module_system::ErrorCode::TimeoutOutcomeUnknown),
          "slow command timeout");
    auto busy = manager.command(module, {}, control::Clock::now() + command_probe_timeout);
    check(!busy && busy.error().is(vinc::module_system::ErrorCode::Busy),
          "timed out request is still in flight");
    const auto shell_busy = router.execute({module});
    check(!shell_busy && shell_busy.error().is(shell::ErrorCode::Busy) &&
              !shell_busy.error().causes().empty() &&
              shell_busy.error().causes().front().domain == ErrorDomain::ModuleSystem,
          "Shell exposes Busy and retains the ModuleSystem cause");
    check(eventually([&] {
              auto r = manager.command(module, {}, control::Clock::now() + command_probe_timeout);
              return r && r->return_code == 0;
          }),
          "late reply releases busy state");
    manager.begin_shutdown();
    check(!manager.start_module("shellHelper"), "shutdown rejects starts");
    auto pending = manager.wait_shutdown(control::Clock::now() + shutdown_timeout_probe);
    check(!pending && pending.error().is(vinc::module_system::ErrorCode::Timeout),
          "shutdown timeout keeps supervision");
    check(bool(manager.wait_shutdown(control::Clock::now() + shutdown_completion_timeout)),
          "shutdown waits for actual exit");
    check(std::filesystem::exists(files.path / (module + ".stopped")),
          "on_stop completed before shutdown success");
    check(manager.inspect(module)->last_exit.has_value(), "OS exit observed");
}

void test_interrupt_with_hung_module(const std::filesystem::path& executable) {
    Workspace files;
    auto manager_owner = vinc::test::create_manager();
    if (!manager_owner) {
        throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
    }
    auto& manager = **manager_owner;
    register_helper(manager, executable);
    const auto normal = start(manager, files, "slow-stop");
    const auto hung = start(manager, files, "health", "hungNode");
    InputPipe input;
    std::ostringstream output;
    auto shell_owner = checked_value(vinc::Shell::create(manager, output));
    auto& shell = *shell_owner;
    std::atomic<bool> feeder_ok{true};
    vinc::Deadline interrupted_at;
    std::jthread feeder([&] {
        try {
            input.send("unknown-command\n" + hung + " hang\n");
            check(eventually([&] {
                      return std::filesystem::exists(files.path / (hung + ".working"));
                  }),
                  "hang command entered");
            input.send(hung + " fail\nshell health " + hung + "\nhelp\n" + normal + " fail\n");
            check(eventually([&] {
                      return std::filesystem::exists(files.path / (normal + ".failed-command"));
                  }),
                  "other module command executed while first is hung");
            std::this_thread::sleep_for(interrupt_input_settle_delay);
            interrupted_at = control::Clock::now();
            input.send("\x03\x03\x03");
        } catch (...) {
            feeder_ok.store(false);
            input.end();
        }
    });
    check(shell.run(), "Shell run");
    feeder.join();
    check(feeder_ok.load(), "input feeder");
    check(control::Clock::now() - interrupted_at >= 450ms, "Ctrl+C waits for slow normal stop");
    check(control::Clock::now() - interrupted_at < 5s, "Ctrl+C responsive while command is hung");
    check(std::filesystem::exists(files.path / (normal + ".stopped")), "normal process finished cleanup");
    check(!std::filesystem::exists(files.path / (hung + ".stopped")),
          "hung hook required forced termination");
    for (const auto& s : manager.snapshots()) {
        check(s.state == ModuleState::Stopped && s.last_exit.has_value(), "all process exits confirmed");
    }

    const auto text = output.str();
    check(text.find("Unknown command") != std::string::npos && text.find("returned 17") != std::string::npos,
          "interactive failures are displayed");
    check(text.find("Busy:") != std::string::npos && text.find("[Modules]") != std::string::npos,
          "busy reporting and help stay responsive");
    check(text.contains("ready=true health=healthy current=true reason=\"等待來源\\u001b[31m\\u000a\""),
          "health reads the last safe report without waiting for the hung command");
    check(text.find("All module processes exited; Message Bus cleanup complete.") != std::string::npos,
          "shutdown completion displayed after confirmation");
}

void test_exit_and_eof(const std::filesystem::path& executable) {
    for (const bool eof : {false, true}) {
        Workspace files;
        auto manager_owner = vinc::test::create_manager();
        if (!manager_owner) {
            throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
        }
        auto& manager = **manager_owner;
        register_helper(manager, executable);
        const auto module = start(manager, files, "normal");
        InputPipe input;
        std::ostringstream output;
        auto shell_owner = checked_value(vinc::Shell::create(manager, output));
        auto& shell = *shell_owner;
        if (eof) {
            input.end();
        } else {
            input.send("exit\n");
        }

        check(shell.run(), "Shell run");
        check(std::filesystem::exists(files.path / (module + ".stopped")) &&
                  manager.inspect(module)->last_exit.has_value(),
              "exit and EOF use the same full shutdown");
    }
}

void test_active_and_retired_names(const std::filesystem::path& executable) {
    Workspace files;
    auto manager = checked_value(vinc::test::create_manager());
    register_helper(*manager, executable);
    shell::CommandRouter router(*manager);
    check(router.initialize(), "initialize lifecycle router");
    const std::vector<std::string> args{"shellHelper", "--name", "reused", "normal", utf8(files.path)};

    const auto first = checked_value(router.execute({"shellHelper", "--name", "reused", "health", utf8(files.path)}));
    const auto original = manager->inspect("reused");
    check(original && first.message == "Started reused (MID=" + std::to_string(original->mid) + ")",
          "start receipt identifies the approved name and MID");
    check(!router.execute(args), "duplicate startup refused");
    check(eventually([&] {
              const auto diagnostics = checked_value(router.execute({"help", "--verbose"})).message;
              const auto history = diagnostics.find("[Module History]");
              const auto rejected = diagnostics.find("<unnamed> Failed MID=", history);
              return rejected != std::string::npos &&
                     diagnostics.find("type=shellHelper", rejected) != std::string::npos;
          }), "history identifies an unnamed startup failure by type and MID");
    check(checked_value(router.execute({"reused", "--help"})).code == 42,
          "failed duplicate did not displace the original owner");
    check(manager->stop_module(original->mid, control::Clock::now() + fixture_wait_timeout), "stop original");
    const auto old_row = "reused Stopped MID=" + std::to_string(original->mid);
    const auto stopped = checked_value(router.execute({"shell", "health", "reused"})).message;
    check(stopped.starts_with(old_row + " ready=false health=healthy current=false") &&
              stopped.contains("changedAgoMs=") && !stopped.contains("changedAgoMs=null"),
          "name resolves to the latest retained health when no active owner exists");
    check(!checked_value(router.execute({"help"})).message.contains("reused"), "retired name in active help");
    check(checked_value(router.complete("reus")).choices.empty(), "retired name offered for completion");
    check(checked_value(router.complete("shell health reus")).choices.empty(),
          "health completion omits history");
    check(!router.execute({"reused", "fail"}) && !router.complete("reused "),
          "terminal diagnostics cannot receive commands or completions");

    const auto second = checked_value(router.execute(args));
    const auto current = manager->inspect("reused");
    check(current && current->mid != original->mid &&
              second.message == "Started reused (MID=" + std::to_string(current->mid) + ")",
          "replacement has a distinct receipt");
    const auto active_row = "reused Running MID=" + std::to_string(current->mid);
    const auto active = checked_value(router.execute({"shell", "health", "reused"})).message;
    check(active == active_row + " ready=true health=unknown current=false reason=null changedAgoMs=null",
          "new owner starts without a report");
    check(checked_value(router.complete("shell health reus")).choices == std::vector<std::string>{"reused"},
          "health completion uses active names");
    const auto numeric = start(*manager, files, "normal", std::to_string(original->mid));
    check(checked_value(router.execute({"shell", "health", numeric})).message.starts_with(numeric + " Running MID="),
          "a numeric name is distinct from its namesake MID");
    const std::vector<std::string> previous{"shell", "health", "--mid", std::to_string(original->mid)};
    check(checked_value(router.execute(previous)).message.starts_with(old_row + " ready=false health=healthy"),
          "exact MID still selects the stopped owner");
    const auto compact = checked_value(router.execute({"help"})).message;
    check(compact.contains(active_row) && !compact.contains(old_row), "compact help uses active MID only");
    const auto verbose = checked_value(router.execute({"help", "--verbose"})).message;
    const auto history = verbose.find("[Module History]");
    check(history != std::string::npos && verbose.find(active_row) < history &&
              verbose.find(old_row, history) != std::string::npos, "active and retained MIDs are separate");
    check(checked_value(router.execute({"reused", "--help"})).code == 42, "dispatch to current MID");
    check(checked_value(router.complete("reused ")).choices == std::vector<std::string>{"alpha", "beta"},
          "completion uses the running replacement");
    check(manager->forget_module(original->mid), "forget retired MID");
    const auto forgotten = router.execute(previous);
    check(!forgotten && forgotten.error().is(shell::ErrorCode::CommandFailed),
          "forgotten MID cannot fall back to the same-name replacement");
    check(manager->stop_module(numeric, control::Clock::now() + fixture_wait_timeout), "stop numeric owner");
    check(!checked_value(router.execute({"help", "--verbose"})).message.contains(old_row),
          "forgotten MID disappeared from diagnostics");
    check(checked_value(router.execute({"reused", "--help"})).code == 42, "forget preserved active MID");
    check(manager->stop_module(current->mid, control::Clock::now() + fixture_wait_timeout), "stop replacement");

    // The stop waiter can wake just before the supervisor releases the name.
    // A later registration must win over diagnostics retained for that name.
    check(eventually([&] {
              const auto registered = manager->register_module_type({"reused", executable, {}});
              if (!registered && registered.error().is(module_system::ErrorCode::NameExists)) {
                  return false;
              }
              check(registered, "register former instance name as ModuleType");
              return true;
          }), "replacement released its name");
    check(checked_value(router.complete("reused ")).choices.empty(), "ModuleType completion wins over history");
    // The fixture exports only "shellHelper". This alias must reach startup
    // and fail Plugin validation, without attempting to command the old MID.
    const auto launched = router.execute({"reused"});
    check(!launched && launched.error().is(shell::ErrorCode::StartFailed),
          "ModuleType dispatch wins over history");
}

void test_contract_notification(const std::filesystem::path& executable) {
    Workspace files;
    auto manager = checked_value(vinc::test::create_manager());
    register_helper(*manager, executable);
    const auto module = start(*manager, files, "normal");
    shell::CommandRouter router(*manager);
    std::uint64_t cursor = 0;
    check(router.contract_notifications(cursor).empty(), "no speculative fault");
    (void)manager->command(module, {"contract"}, control::Clock::now() + crash_command_timeout);
    check(eventually([&] { return manager->inspect(module)->state == ModuleState::Failed; }), "fault reaped");
    const auto notification = router.contract_notifications(cursor);
    check(notification.find("[Module fault] node MID=") != std::string::npos &&
              notification.find("index=10 size=3") != std::string::npos, "central fault notification");
    check(router.contract_notifications(cursor).empty(), "notification cursor avoids duplicates");
    const auto compact = checked_value(router.execute({"help"}));
    check(compact.message.find("node Failed MID=") == std::string::npos &&
              compact.message.find("[Module fault]") == std::string::npos &&
              compact.message.find("domain=") == std::string::npos,
          "compact help excludes terminal failures");
    const auto help = checked_value(router.execute({"help", "--verbose"}));
    check(help.message.contains("[Module History]") && help.message.contains("node Failed MID=") &&
              help.message.contains("[Module fault] node MID="), "history retains failed MID and diagnostic");
    check(!std::filesystem::exists(files.path / (module + ".stopped")), "no fatal cleanup hook");
    InputPipe input;
    std::ostringstream output;
    auto shell = checked_value(Shell::create(*manager, output));
    input.send("exit\n");
    check(shell->run(), "central Shell survives fault");
    check(output.str().find("[Module fault] node MID=") != std::string::npos,
          "local Shell automatically renders retained diagnostic");
}

void test_debug_gate_shutdown(const std::filesystem::path& executable) {
    auto manager = checked_value(vinc::test::create_manager());
    register_helper(*manager, executable);
    InputPipe input;
    std::ostringstream output;
    auto shell = checked_value(Shell::create(*manager, output));
    std::atomic<bool> feeder_ok{true};
    std::jthread feeder([&] {
        try {
            input.send("debug start shellHelper\n");
            check(eventually([&] {
                const auto snapshots = manager->snapshots();
                return !snapshots.empty() && snapshots.front().debug_waiting;
            }), "Shell debug start reaches pre-load gate");
            input.send("help\n");
            std::this_thread::sleep_for(interrupt_input_settle_delay);
            input.send("\x03");
        } catch (...) {
            feeder_ok = false;
            input.end();
        }
    });
    check(shell->run(), "Shell debug shutdown");
    feeder.join();
    check(feeder_ok, "debug input feeder");
    const auto snapshots = manager->snapshots();
    check(snapshots.size() == 1 && snapshots.front().last_exit.has_value(), "Ctrl+C reclaims waiting Host");
    check(output.str().find("DEBUG") != std::string::npos, "help remains usable at debug gate");
}

void test_system_health(const std::filesystem::path& executable) {
    Workspace files;
    auto manager = checked_value(vinc::test::create_manager());
    shell::CommandRouter router(*manager);
    check(router.initialize(), "initialize system health router");
    detail::SystemModuleOptions options;
    options.name = "ui";
    check(detail::ManagerAccess::register_system_module(*manager, {"shellHelper", executable, {}}, options),
          "register protected health fixture");
    const auto mid = checked_value(detail::ManagerAccess::start_system_module(
        *manager, "shellHelper", {"--name", "ui", "health", utf8(files.path)}));
    check(manager->wait_running(mid, control::Clock::now() + fixture_wait_timeout), "wait for system health");
    const auto row = "ui Running MID=" + std::to_string(mid) + " ready=true health=healthy current=true";
    check(checked_value(router.execute({"shell", "health", "ui"})).message.starts_with(row),
          "System Module health by reserved name bypasses the service hook");
    check(checked_value(router.execute({"shell", "health", "--mid", std::to_string(mid)})).message.starts_with(row),
          "System Module health by MID");
    check(!checked_value(router.execute({"help"})).message.contains("ui Running MID="), "compact help hides System Modules");
    check(manager->wait_shutdown(control::Clock::now() + fixture_wait_timeout), "shutdown system health fixture");
}

void test_help_dispatch(const std::filesystem::path& executable) {
    auto manager = checked_value(vinc::test::create_manager());
    register_helper(*manager, executable);
    shell::CommandRouter router(*manager);
    check(router.initialize(), "initialize help router");
    check(router.execute({"shellHelper", "--help"}), "ModuleType help reaches startup hook");
    check(checked_value(router.execute({"node", "startup-help"})).code == 43,
          "startup hook received the original help flag");
    check(checked_value(router.execute({"node", "-h"})).code == 41 &&
              checked_value(router.execute({"node", "--help"})).code == 42,
          "Module help reaches its command hook unchanged");

    InputPipe input;
    std::ostringstream output;
    auto shell = checked_value(Shell::create(*manager, output));
    input.send("output private_argument\nshell -e\nparam nonsense\nshell --error\n");
    for (const std::string name : {"help", "shell", "log", "param", "debug", "srun", "scancel", "sstatus",
                                   "output", "exit", "disconnect", "resume"}) {
        input.send(name + " -h\n" + name + " --help\n");
    }
    input.send("sstatus\nhelp\nexit\n");
    check(shell->run(), "local help and normal exit");
    const auto rendered = output.str();
    check(rendered.find("output: Invalid arguments.") != std::string::npos &&
              rendered.find("Param (domain=") != std::string::npos &&
              rendered.find("private_argument") == std::string::npos,
          "local interactive failures are summarized and inspectable without retaining arguments");
    for (const std::string name : {"help", "shell", "log", "param", "debug", "srun", "scancel", "sstatus",
                                   "output", "exit", "disconnect", "resume"}) {
        const auto first = rendered.find("Usage: " + name);
        check(first != std::string::npos && rendered.find("Usage: " + name, first + 1) != std::string::npos,
              "both local help aliases render before shutdown");
    }
    check(rendered.find("No script is running") != std::string::npos &&
              rendered.find("[Modules]") != std::string::npos,
          "help neither launches a script nor shuts down the Shell");
    check(rendered.find("[ModuleTypes]\n  shellHelper\n\n[Modules]") != std::string::npos,
          "local interactive help renders ModuleTypes below its heading");
}

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }

    try {
        check(shell::initialize_tcl(argv[0]), "initialize Tcl");
        const auto exe = std::filesystem::absolute(argv[1]);
        test_help_dispatch(exe);
        test_system_health(exe);
        test_debug_gate_shutdown(exe);
        test_active_and_retired_names(exe);
        test_contract_notification(exe);
        test_output_and_prompt(exe);
        test_restart_output_generation(exe);
        test_command_timeout_and_shutdown(exe);
        test_terminal_failure_waits_for_process(exe);
        test_interrupt_with_hung_module(exe);
        test_exit_and_eof(exe);
        std::cout << "shell integration tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
