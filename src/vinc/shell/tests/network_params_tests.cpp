#include "../../../../tests/support/manager.hpp"
#include <vinc/shell/detail/command_router.hpp>
#include <vinc/shell/detail/network_params.hpp>
#include <fstream>
#include <iostream>

namespace {
using namespace vinc;
using Access = detail::ManagerAccess;

void check(bool condition, const char* text) {
    if (!condition) {
        throw std::runtime_error(text);
    }
}

template<class T> T take(Result<T> result) {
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

struct Directory {
    std::filesystem::path path = std::filesystem::temp_directory_path() / test::instance_name();
    Directory() {
        std::filesystem::create_directories(path);
    }
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void verify_peer_settings() {
    Directory directory;
    const auto instance = test::instance_name();
    auto manager = take(Access::create(instance, {}, test::host_path()));
    take(Access::configure_params(*manager, directory.path));
    check(take(Access::configure_network_from_params(*manager)).empty(), "no network Host by default");
    shell::CommandRouter router(*manager);
    take(router.initialize());
    const auto values = take(Access::read_params(*manager, {
        "vinc.network_enabled", "vinc.network_name", "vinc.network_port", "vinc.network_interface"}));
    for (const auto& [name, entry] : values) {
        check(entry.restart_hint == param::RestartHint::App && entry.permission == param::Permission::Limited,
              "peer settings require App restart and central write authority");
    }
    check(!take(values.at("vinc.network_enabled").get<bool>()), "network is opt-in");
    check(take(values.at("vinc.network_name").get<std::string>()) == instance, "default identity");
    check(take(values.at("vinc.network_port").get<std::uint16_t>()) == 31412, "default peer port");
    check(take(values.at("vinc.network_interface").get<std::string>()).empty(), "default OS interface");
    check(!router.execute({"network", "peers"}), "disabled service cannot accept peer commands");
    check(!manager->register_micro_program("network", [](auto&) { return 0; }), "network command reserved");

    take(router.execute({"param", "set", "vinc.network_name", "desk-2"}));
    take(router.execute({"param", "set", "vinc.network_port", "65535"}));
    take(router.execute({"param", "set", "vinc.network_interface", "127.0.0.1"}));
    take(router.execute({"param", "set", "vinc.network_peers", "robot=127.0.0.1:31412"}));
    for (const auto* bad : {"x", "x=0.0.0.0:123", "x=127.0.0.1:0", "x=127.0.0.1:33,",
                            "x=127.0.0.1:33,x=127.0.0.2:77"}) {
        check(!router.execute({"param", "set", "vinc.network_peers", bad}), "invalid manual peer");
    }
    take(router.execute({"param", "set", "vinc.network_enabled", "true"}));
    for (const auto& name : {"", "Name", "bad/name", "@other", "two words"}) {
        check(!router.execute({"param", "set", "vinc.network_name", name}), "invalid network name");
    }
    check(!router.execute({"param", "set", "vinc.network_name", std::string(49, 'a')}), "overlong name");
    for (const auto& ip : {"0.0.0.0", "224.0.0.1", "localhost", "127.0.0.256", "::1"}) {
        check(!router.execute({"param", "set", "vinc.network_interface", ip}), "invalid network interface");
    }
    for (const auto& port : {"-1", "0", "65536"}) {
        check(!router.execute({"param", "set", "vinc.network_port", port}), "invalid network port");
    }
    take(router.execute({"param", "save"}));
    check(take(router.execute({"network", "status"})).message.starts_with("network disabled"),
          "live status does not follow pending edits");
    manager.reset();

    auto restarted = take(Access::create(instance, {}, test::host_path()));
    take(Access::configure_params(*restarted, directory.path));
    const auto args = take(Access::configure_network_from_params(*restarted));
    check(args.size() == 12 && args[0] == "--name" && args[1] == "desk-2" &&
          args[2] == "--vid" && std::stoull(args[3]) != 0 && args[4] == "--port" &&
          args[5] == "65535" && args[6] == "--interface" && args[7] == "127.0.0.1" &&
          args[8] == "--peer" && args[9] == "robot" && args[10] == "127.0.0.1" && args[11] == "31412",
          "only validated saved settings reach the supervised network process");
    check(Access::network_startup(*restarted) == detail::NetworkStartup::Enabled, "startup enabled");

    // Simulate a type-correct but invalid hand-edited file without involving
    // the Shell validator. The App must not start a wildcard network listener.
    take(Access::set_param(*restarted, "network_interface", std::string{"0.0.0.0"}));
    take(Access::param_command(*restarted, {"save"}));
    restarted.reset();
    auto invalid = take(Access::create(instance, {}, test::host_path()));
    take(Access::configure_params(*invalid, directory.path));
    auto rejected = Access::configure_network_from_params(*invalid);
    check(!rejected && rejected.error().is(module_system::ErrorCode::ParamFailed), "reject invalid saved setting");
    check(Access::network_startup(*invalid) == detail::NetworkStartup::Failed, "configuration failure is visible");
    take(Access::param_command(*invalid, {"set", "vinc.network_interface", ""}));
}

void verify() {
    Directory directory;
    const auto name = test::instance_name();
    auto manager = take(Access::create(name, {}, test::host_path()));
    take(Access::configure_params(*manager, directory.path));
    auto settings = std::make_shared<shell::NetworkParams>(*manager);
    const auto initial = take(settings->configure({}, {}, {}));
    check(initial.ip == "127.0.0.1" && initial.port == 31410, "new defaults");
    auto entries = take(Access::read_params(*manager, {"vinc.shell_ip", "vinc.shell_port"}));
    check(entries.at("vinc.shell_port").restart_hint == param::RestartHint::App, "App restart hint");
    check(entries.at("vinc.shell_ip").permission == param::Permission::Limited, "limited central ownership");

    const auto overridden = take(settings->configure({}, "::1", std::uint16_t{0}));
    check(overridden.ip == "::1" && overridden.port == 0, "IPv6 and ephemeral CLI overrides");
    entries = take(Access::read_params(*manager, {"vinc.shell_ip", "vinc.shell_port"}));
    check(take(entries.at("vinc.shell_port").get<std::uint16_t>()) == 0, "CLI visible in live Param");
    check(std::get<std::uint16_t>(entries.at("vinc.shell_port").default_value) == 31410,
          "CLI does not change declaration default");
    auto invalid_cli = settings->configure({}, "localhost", std::uint16_t{12});
    check(!invalid_cli && invalid_cli.error().is(shell::ErrorCode::InvalidArgument), "CLI numeric IP only");

    shell::CommandRouter local(*manager, false, settings);
    shell::CommandRouter remote(*manager, true, settings);
    const auto corrected = take(local.execute({"param", "set", "vinc.shell_ip", "invalid"}));
    check(corrected.message.find("restored ::1") != std::string::npos, "invalid edit restores last accepted IP");
    take(remote.execute({"param", "set", "vinc.shell_ip", "127.0.0.1"}));
    const auto corrected_again = take(local.execute({"param", "set", "vinc.shell_ip", "other-invalid"}));
    check(corrected_again.message.find("restored 127.0.0.1") != std::string::npos,
          "routers share accepted state");
    check(!remote.execute({"param", "set", "vinc.shell_port", "65536"}), "out of range port rejected");
    check(!remote.execute({"param", "set", "vinc.shell_port", "-1"}), "negative port rejected");
    take(local.execute({"param", "save"}));
    take(remote.execute({"param", "set", "vinc.shell_port", "12345"}));
    check(take(settings->configure({}, {}, {})).port == 12345, "live desired port available on next start");
    settings.reset();
    manager.reset();

    auto restarted = take(Access::create(name, {}, test::host_path()));
    take(Access::configure_params(*restarted, directory.path));
    shell::NetworkParams loaded(*restarted);
    check(take(loaded.configure({}, {}, {})).port == 0, "unsaved edit does not replace saved port");
    // Bypass the consumer only to emulate a user-authored invalid file.
    take(Access::param_command(*restarted, {"set", "vinc.shell_ip", "invalid-file"}));
    take(Access::param_command(*restarted, {"save"}));
    restarted.reset();

    auto repaired = take(Access::create(name, {}, test::host_path()));
    take(Access::configure_params(*repaired, directory.path));
    shell::NetworkParams from_file(*repaired);
    check(take(from_file.configure({}, {}, {})).ip == "127.0.0.1", "invalid file falls back before bind");
    const auto file = directory.path / name / "params.toml";
    std::ifstream input(file);
    const std::string saved((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    check(saved.find("invalid-file") != std::string::npos, "correction does not implicitly save");
}
}

int main() {
    try {
        verify();
        verify_peer_settings();
        std::cout << "Shell network Param tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
