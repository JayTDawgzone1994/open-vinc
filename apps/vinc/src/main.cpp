#include <vinc/module/host/python_modules.hpp>
#include <vinc/control_api/endpoint.hpp>
#include <vinc/osal/error.hpp>
#include <vinc/osal/path.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/module/detail/module_runtime.hpp>
// Framework-owned process entry: dispatch Host launches before central services.
// Central then parses -S, registers modules and enters the Shell/deployment loop.

#include <vinc/shell/detail/shell.hpp>
#include <vinc/shell/detail/tcl_runtime.hpp>
#include <module_catalog.hpp>
#include <vinc_python_config.hpp>
#include <vinc/config.hpp>
#include <fstream>
#include <iostream>
#include <charconv>
#include <chrono>
#include <limits>
#ifdef VINC_STARTUP_UI_ERRORS
#include <vinc/ui/error.hpp>
#endif
#ifdef VINC_COMPOSED_APP
#include <vinc_app_config.hpp>
#endif
#ifdef VINC_EMBEDDED_STARTUP
#include <embedded_startup.hpp>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
constexpr int success_exit_code = 0;
constexpr int startup_failure_exit_code = 1;
constexpr int invalid_arguments_exit_code = 2;

// CLI admission limits retain the existing ranges; SocketShell validates its own options too.
constexpr std::uint32_t maximum_port = (std::numeric_limits<std::uint16_t>::max)();
constexpr std::uint32_t maximum_timeout_seconds = 86400;
constexpr std::uint32_t minimum_send_timeout_seconds = 1;
constexpr std::uint32_t minimum_connections = 1;

constexpr const char* usage =
    "Usage: application [--shell-ip IP] [--shell-port PORT] [--shell-disconnect-timeout SECONDS]\n"
    "            [--shell-send-timeout SECONDS] [--shell-max-connections 1..8]\n"
    "            [--python PATH] [--control]\n"
    "Control enables a local management socket without authentication for this run.\n"
#ifdef VINC_EMBEDDED_STARTUP
    "Startup script is embedded; -S is not accepted.\n"
#else
    "            [-S file.tcl [args...]]\n"
#endif
    "Defaults: 127.0.0.1:31410 (Param may override), 30-second disconnect/send timeouts, 8 connections.\n"
    "Raw TCP, no authentication or encryption. Port 0 selects an ephemeral port.\n";

struct StartupOptions {
    bool control = false;
    std::filesystem::path script;
    std::vector<std::string> script_arguments;
    vinc::shell::SocketShellOptions network;
    std::optional<std::string> shell_ip;
    std::optional<std::uint16_t> shell_port;
    std::filesystem::path python;
};

#ifdef VINC_DEPLOYED_APP
// Publication can leave the executable visible before its resources are
// committed. Both central and Host must reject such a launch before use.
std::optional<std::string_view> deployment_issue(const std::filesystem::path& root) {
    std::error_code error;
    const auto pending = std::filesystem::symlink_status(root / ".vinc-app-pending", error);
    if (pending.type() != std::filesystem::file_type::not_found) {
        return "pending or unreadable deployment (.vinc-app-pending)";
    }

    const auto owner = root / ".vinc-app-owner";
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(owner, error))) {
        return "missing or invalid deployment identity (.vinc-app-owner)";
    }

    const auto expected = "VINC-APP-2|" + std::string(vinc::app::target_name) + "|" +
                          std::string(vinc::app::instance_name) + "\n";
    std::string actual(expected.size(), '\0');
    std::ifstream input(owner, std::ios::binary);
    input.read(actual.data(), static_cast<std::streamsize>(actual.size()));
    if (!input || actual != expected || input.peek() != std::char_traits<char>::eof() || input.bad()) {
        return "incompatible deployment identity (.vinc-app-owner)";
    }

    // The deployment tool verifies the inventory. Normal startup only checks
    // for a completed package, without hashing every Module or UI resource.
    const auto manifest = root / ".vinc-owned-files";
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(manifest, error)) ||
        std::filesystem::file_size(manifest, error) == 0 || error) {
        return "missing or invalid deployment manifest (.vinc-owned-files)";
    }

    return {};
}

void register_python_modules(vinc::ModuleManager& manager, const std::filesystem::path& root,
                             const std::filesystem::path& python, vinc::shell::StartupReport& report) {
    const auto bootstrap = root / "runtime/python/vinc/bootstrap.py";
    // Managed types take precedence. The same scanner rejects collisions with
    // any native or previously registered Python type, including case aliases.
    for (const auto& sources : {root / "runtime/modules/python", root / "extensions/python"}) {
        auto discovered = vinc::discover_python_modules(manager, sources, bootstrap, python);
        if (!discovered) {
            report.entries.push_back({"Python discovery", "unable to scan Module sources", discovered.error()});
            continue;
        }

        for (const auto& issue : discovered->issues) {
            auto path = vinc::osal::path_to_utf8(issue.path);
            report.entries.push_back({"Python Module", "unable to register " + (path ? *path : "<invalid path>"),
                                      issue.error});
        }
    }
}
#endif

// Internal CLI control flow, not a framework error API. Help exits before service creation.
enum class ParseAction {
    Start,
    ShowHelp,
    InvalidArguments
};

ParseAction parse_arguments(int argc, char** argv, StartupOptions& options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view name(argv[index]);
        if (name == "--control") {
            options.control = true;
            continue;
        }
        if (name == "--help") {
            return ParseAction::ShowHelp;
        }

#ifdef VINC_EMBEDDED_STARTUP
        if (name == "-S") {
            std::cerr << "This application has a fixed embedded startup script; -S is not accepted.\n";
            return ParseAction::InvalidArguments;
        }
#endif

        ++index;
        if (index == argc || !*argv[index]) {
            return ParseAction::InvalidArguments;
        }

        if (name == "-S") {
            auto path = vinc::osal::path_from_utf8(argv[index]);
            if (!path) {
                std::cerr << "Invalid script path: " << vinc::error_to_string(path.error()) << '\n';
                return ParseAction::InvalidArguments;
            }

            options.script = std::move(*path);
            // Everything after the script path belongs to Tcl, even tokens resembling CLI options.
            options.script_arguments.assign(argv + index + 1, argv + argc);
            break;
        }

        if (name == "--python") {
            auto path = vinc::osal::path_from_utf8(argv[index]);
            if (!path) {
                return ParseAction::InvalidArguments;
            }
            std::error_code error;
            options.python = std::filesystem::absolute(*path, error);
            if (error) {
                return ParseAction::InvalidArguments;
            }
            continue;
        }

        if (name == "--shell-ip") {
            options.shell_ip = argv[index];
            continue;
        }

        const std::string_view value(argv[index]);
        std::uint32_t number = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
            return ParseAction::InvalidArguments;
        }

        if (name == "--shell-port" && number <= maximum_port) {
            options.shell_port = static_cast<std::uint16_t>(number);
        } else if (name == "--shell-disconnect-timeout" && number <= maximum_timeout_seconds) {
            options.network.disconnect_timeout = std::chrono::seconds(number);
        } else if (name == "--shell-send-timeout" && number >= minimum_send_timeout_seconds &&
                   number <= maximum_timeout_seconds) {
            options.network.send_timeout = std::chrono::seconds(number);
        } else if (name == "--shell-max-connections" && number >= minimum_connections &&
                   number <= vinc::config::shell_socket_max_connections) {
            options.network.max_connections = number;
        } else {
            return ParseAction::InvalidArguments;
        }
    }

    if (options.python.empty() && !vinc::app::python_executable.empty()) {
        auto path = vinc::osal::path_from_utf8(vinc::app::python_executable);
        if (!path) {
            std::cerr << "Invalid configured Python path: " << vinc::error_to_string(path.error()) << '\n';
            return ParseAction::InvalidArguments;
        }

        options.python = std::move(*path);
    }

    return ParseAction::Start;
}

// Admit each official instance once. Manager owns retries after this initial
// readiness wait; a failed attempt must not stop central or cancel recovery.
std::string module_start_reason(const std::string& type, const vinc::Error& error) {
    // Presentation may explain a cause; control flow still uses the outer error.
    for (const auto& cause : error.causes()) {
        const auto detail = vinc::Error::from_raw(cause.domain, cause.code, cause.operation, cause.native);
        if (type == "vincNetwork" && detail.is_operation(vinc::osal::ErrorOperation::BindSocket)) {
            return "unable to bind the peer listener; check vinc.network_interface and vinc.network_port";
        }
#ifdef VINC_STARTUP_UI_ERRORS
        if (detail.is(vinc::ui::ErrorCode::BindFailed)) {
            return "unable to bind the configured UI endpoint; check ui.port and diagnostic details";
        }
#endif
    }
    using Code = vinc::module_system::ErrorCode;
    if (error.is(Code::HookFailed)) {
        return "initialization hook failed; see diagnostic details";
    }
    if (error.is(Code::HookException)) {
        return "initialization hook raised an exception";
    }
    if (error.is(Code::PluginLoadFailed)) {
        return "unable to load the Module plugin";
    }

    return "unable to start the Module; see diagnostic details";
}

void start_official(vinc::ModuleManager& manager, const std::string& type,
                    const std::string& display_name, const std::string& ready_description,
                    vinc::shell::StartupReport& report, std::vector<std::string> arguments = {}) {
    // Legacy library-only fixtures may omit official types. Composed Apps always
    // include them; failures here remain local so later startup can continue.
    if (!manager.has_module_type(type)) {
        return;
    }

    auto started = vinc::detail::ManagerAccess::start_system_module(manager, type, std::move(arguments));
    if (!started) {
        report.entries.push_back({display_name, module_start_reason(type, started.error()), started.error()});
        return;
    }

    const auto identity = " (MID=" + std::to_string(*started) + ")";
    auto ready = manager.wait_started(*started);
    if (ready) {
        report.entries.push_back({display_name, ready_description + identity, {}});
        return;
    }

    report.entries.push_back({display_name, module_start_reason(type, ready.error()) + identity, ready.error()});
    const auto snapshot = manager.inspect(*started);
    if (snapshot && snapshot->last_failure && snapshot->last_failure->error != ready.error()) {
        report.entries.back().related_error = snapshot->last_failure->error;
    }

    // The supervisor retains ownership and applies the System Module retry
    // window. A failed initial readiness wait must not disable that recovery.
}

vinc::Result<void> run_services(StartupOptions& options, vinc::shell::StartupReport& report,
                                const std::filesystem::path& native_executable) {
    auto failed = [&](std::string name, std::string description, const vinc::Error& error) -> vinc::Result<void> {
        report.entries.push_back({std::move(name), std::move(description), error});
        return std::unexpected(error);
    };
    auto executable_text = vinc::osal::path_to_utf8(native_executable);
    if (!executable_text) {
        return failed("Application", "unable to convert the executable path", executable_text.error());
    }

#ifdef VINC_DEPLOYED_APP
    constexpr auto layout = vinc::shell::TclLayout::DeployedApp;
#else
    constexpr auto layout = vinc::shell::TclLayout::Standalone;
#endif
    auto initialized = vinc::shell::initialize_tcl(executable_text->c_str(), layout);
    if (!initialized) {
        return failed("Tcl", "unable to initialize script runtime", initialized.error());
    }
    report.entries.push_back({"Tcl", "script runtime initialized", {}});
    const auto directory = native_executable.parent_path();
    auto owner = vinc::detail::ManagerAccess::create(std::string(vinc::app::instance_name), {},
        native_executable);
    if (!owner) {
        return failed("Module Manager", "unable to initialize process supervision", owner.error());
    }

    report.entries.push_back({"Module Manager", "process supervision initialized", {}});
    auto& manager = **owner;
    auto parameters = vinc::detail::ManagerAccess::configure_params(manager, directory / "vinc_data");
    if (!parameters) {
        // Persistence failure leaves the live service available with registered defaults.
        report.entries.push_back({"Parameters", "persistence unavailable; live parameters remain available",
                                  parameters.error()});
    } else {
        report.entries.push_back({"Parameters", "persistence configured", {}});
    }

    // Load and validate the requested policy before the first filesystem Log
    // operation. StartupReport retains errors while no file destination exists.
    auto logging = vinc::detail::ManagerAccess::configure_log_from_params(manager, directory / "vinc_data");
    if (!logging) {
        report.entries.push_back({"Log", "file output unavailable", logging.error()});
    } else if (!logging->enabled) {
        report.entries.push_back({"Log", "file output disabled by startup settings; collection available", {}});
    } else {
        report.diagnostics_available = true;
        report.entries.push_back({"Log", "file output configured", {}});
    }

    // Shell must be destroyed before its manager. Reserve Shell/Tcl command names
    // before registering module factories, so collisions fail at registration.
    auto shell_owner = vinc::Shell::create(manager, std::cout);
    if (!shell_owner) {
        return failed("Shell", "unable to initialize command services", shell_owner.error());
    }
    auto& shell = **shell_owner;
    report.entries.push_back({"Shell", "command and script services initialized", {}});
    auto registered = vinc::register_built_modules(manager, directory);
    if (!registered) {
        return failed("Module Catalog", "unable to register ModuleTypes", registered.error());
    }
    report.entries.push_back({"Module Catalog", "built-in ModuleTypes registered", {}});

#ifdef VINC_DEPLOYED_APP
    if constexpr (vinc::app::python_enabled) {
        register_python_modules(manager, directory, options.python, report);
    }
#endif

    // Freeze the App's identity and configure Bus admission before any Host
    // can start. Disabled Apps never launch a network Host or open a peer port.
    using Access = vinc::detail::ManagerAccess;
    auto prepare_control = [&]() -> vinc::Result<bool> {
        auto retired = vinc::control_api::retire_endpoint(vinc::app::instance_name);
        if (!retired) {
            return std::unexpected(retired.error());
        }
        auto registered = Access::register_param(manager, "control_enabled", false, vinc::param::RestartHint::App);
        if (!registered) {
            return std::unexpected(registered.error());
        }
        auto values = Access::read_params(manager, {"vinc.control_enabled"});
        if (!values) {
            return std::unexpected(values.error());
        }
        auto configured = values->at("vinc.control_enabled").get<bool>();
        if (!configured) {
            return std::unexpected(configured.error());
        }
        return options.control || *configured;
    };
    auto control = prepare_control();
    auto peer_arguments = vinc::detail::ManagerAccess::configure_network_from_params(manager);
    if (!peer_arguments) {
        report.entries.push_back({"VINC to VINC", "unable to prepare network settings", peer_arguments.error()});
    }

    auto network = shell.configure_socket_params(std::move(options.network), options.shell_ip, options.shell_port);
    if (!network) {
        return failed("Socket Shell", "unable to prepare listener parameters", network.error());
    }

    const auto endpoint = shell.start_socket_shell(std::move(*network));
    if (!endpoint) {
        return failed("Socket Shell", "unable to start listener", endpoint.error());
    }
    const auto address = std::visit([](const auto& ip) { return ip.to_string(); }, endpoint->address);
    report.entries.push_back({"Socket Shell", "listening on " + address + ':' +
        std::to_string(endpoint->port) + " (Raw TCP)", {}});

    start_official(manager, "webUi", "Web UI", "browser workspace initialized", report);
    start_official(manager, "bagRecorder", "Bag Recorder", "idle, waiting for recording commands", report);
    if (peer_arguments && !peer_arguments->empty()) {
        start_official(manager, "vincNetwork", "VINC to VINC", "peer service initialized", report,
                       std::move(*peer_arguments));
    }
    if (!control) {
        report.entries.push_back({"Control API", "unable to prepare local management", control.error()});
    } else if (*control) {
#ifdef VINC_EMBEDDED_STARTUP
        const bool has_script = !std::string_view(vinc::app::startup_script).empty();
#else
        const bool has_script = !options.script.empty();
#endif
        auto enabled = Access::enable_control(manager, has_script);
        if (!enabled) {
            report.entries.push_back({"Control API", "unable to create management workers", enabled.error()});
        } else {
            start_official(manager, "vincControl", "Control API", "local management enabled", report);
        }
    }
    shell.set_startup_report(std::move(report));
    report = {};

#ifdef VINC_EMBEDDED_STARTUP
    return shell.run_source(vinc::shell::ScriptSource::embedded(std::string(vinc::app::startup_script)));
#else
    return shell.run(std::move(options.script), std::move(options.script_arguments));
#endif
}
}

int application(int argc, char** argv) {
    try {
        auto executable = vinc::osal::executable_path();
        if (!executable) {
            std::cerr << "Unable to locate the executable: " << vinc::error_to_string(executable.error()) << '\n';
            return startup_failure_exit_code;
        }

#ifdef VINC_DEPLOYED_APP
        if (auto issue = deployment_issue(executable->parent_path())) {
            std::cerr << "App startup refused: " << *issue << ". Rebuild or redeploy the complete App.\n";
            return startup_failure_exit_code;
        }
#endif
        // Reserved internal launches never fall back to central, including unknown
        // bootstrap versions. Later tokens belong to central/script/module arguments.
        if (argc > 1 && vinc::detail::is_module_launch(argv[1])) {
            return vinc::run_module_process(std::vector<std::string>(argv + 1, argv + argc));
        }

        StartupOptions options;
        const auto action = parse_arguments(argc, argv, options);
        if (action == ParseAction::ShowHelp) {
            std::cout << usage;
            return success_exit_code;
        }

        if (action == ParseAction::InvalidArguments) {
            std::cerr << usage;
            return invalid_arguments_exit_code;
        }

        vinc::shell::StartupReport report;
        auto result = run_services(options, report, *executable);
        if (!result) {
            if (!report.entries.empty()) {
                // Before Shell takes ownership, no startup diagnostics were queued to Log.
                report.diagnostics_available = false;
                report.write(std::cerr, false, false);
            } else {
                std::cerr << "Shell failed: " << vinc::error_to_string(result.error()) << '\n';
            }

            return startup_failure_exit_code;
        }
        return success_exit_code;
    } catch (const std::exception& error) {
        std::cerr << "Shell startup failed: " << error.what() << '\n';
        return startup_failure_exit_code;
    }
}
#ifdef _WIN32
// Windows supplies UTF-16 arguments. Convert once to the UTF-8 contract used by
// the framework and Tcl, including non-ASCII script paths and arguments.
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> arguments;
    for (int index = 0; index < argc; ++index) {
        const int length =
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[index], -1, nullptr, 0, nullptr, nullptr);
        if (!length) {
            return invalid_arguments_exit_code;
        }

        // A -1 source length includes the terminator in both the size query and conversion.
        std::string value(static_cast<std::size_t>(length), '\0');
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[index], -1, value.data(), length, nullptr,
                            nullptr);
        value.pop_back();
        arguments.push_back(std::move(value));
    }

    // Finish growing the owning strings before borrowing their addresses for application().
    std::vector<char*> pointers;
    for (auto& argument : arguments) {
        pointers.push_back(argument.data());
    }

    return application(argc, pointers.data());
}
#else
int main(int argc, char** argv) {
    return application(argc, argv);
}
#endif
