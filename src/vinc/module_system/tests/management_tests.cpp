#include "plugin_test_support.hpp"
#include <vinc/module/detail/management_service.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/param/types.hpp>
#include <cmath>

namespace vinc::detail {
using namespace management;
using test::plugin::check;
using test::plugin::take;
using namespace std::chrono_literals;

// Drive the dispatcher without a transport. The live worker still executes every mutation.
struct ManagementTest {
    ManagementService& service;
    std::string app;

    Object call(std::string method, Object p = {}) {
        return service.handle(std::move(method), std::move(p));
    }
    static Object result(const Object& envelope) {
        check(envelope.contains("result") && !envelope.contains("error"), "missing result");
        return std::get<Object>(envelope.at("result").value);
    }
    static void error(const Object& envelope, std::string_view reason) {
        const auto& object = std::get<Object>(envelope.at("error").value);
        check(text(std::get<Object>(object.at("data").value), "reason") == reason, "wrong failure");
    }
    Object request(std::string key) const {
        return {{"appInstanceId", app}, {"operationId", key}};
    }
    Object wait(std::string key) {
        const auto deadline = control::Clock::now() + 10s;
        while (control::Clock::now() < deadline) {
            auto state = result(call("operation.get", request(key)));
            auto phase = text(state, "state");
            if (phase != "running" && phase != "accepted") {
                return state;
            }
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("operation did not finish");
    }
    void write(ModuleManager& manager, std::string suffix, param::Value initial, Value encoding) {
        auto registered = ManagerAccess::register_param(manager, suffix, initial, param::RestartHint::App);
        if (!registered) {
            throw std::runtime_error(suffix + " " + error_to_string(registered.error()));
        }
        auto p = request(suffix);
        p["name"] = "vinc." + suffix;
        p["type"] = param::type_name(param::type_of(initial));
        p["value"] = encoding;
        auto first = result(call("param.set", p));
        check(text(first, "state") == "accepted", "accept typed write");
        auto done = wait(suffix);
        check(text(done, "state") == "succeeded" && text(done, "restartHint") == "app", "typed commit");
        check(done.at("value") == encoding, "typed value changed");
        check(done == result(call("param.set", p)), "deduplicate completed operation");
        auto current = result(call("param.get", {{"name", "vinc." + suffix}}));
        check(text(done, "version") == text(current, "version"), "duplicate commit");
    }
    void check_health_at_capacity(ModuleManager& manager, const std::filesystem::path& directory) {
        // A missing Plugin leaves a real, unreported MID in history without requiring another fixture.
        ModuleType missing;
        missing.name = "missingHealth";
        missing.library = directory / "absent";
        check(manager.register_module_type(std::move(missing)).has_value(), "register missing Plugin");
        const auto mid = take(manager.start_module("missingHealth"));
        const auto deadline = control::Clock::now() + test::plugin::wait_budget;
        while (true) {
            auto snapshot = manager.inspect(mid);
            if (snapshot && snapshot->state == ModuleState::Failed) {
                break;
            }

            check(control::Clock::now() < deadline, "missing Plugin did not leave a diagnostic");
            std::this_thread::sleep_for(test::plugin::poll_interval);
        }

        const Object params{{"mid", std::to_string(mid)}};
        auto report = result(call("module.health", params));
        check(text(report, "mid") == std::to_string(mid) && text(report, "state") == "failed",
              "health lost the target generation");
        check(text(report, "health") == "unknown" && report.at("reason") == nullptr &&
              report.at("changedAgoMs") == nullptr && report.at("ready") == false &&
              report.at("current") == false, "invented a health report for failed startup");
        check(manager.forget_module(mid).has_value(), "forget failed Module");
        error(call("module.health", params), "module_not_found");
    }

    void run(ModuleManager& manager, const std::filesystem::path& directory) {
        const auto info = result(call("control.discover"));
        app = text(info, "appInstanceId");
        const auto* methods = field<Array>(info, "methods");
        check(!app.empty() && text(info, "apiVersion") == "1.1" && methods && methods->size() == 19, "discover");
        const auto* features = field<Object>(info, "features");
        check(features && features->at("topicPrefix") == true, "prefix feature discovery");
        error(call("topic.list", {{"prefix", ""}}), "invalid_params");
        error(call("topic.list", {{"prefix", "camera/"}, {"search", "image"}}), "invalid_params");
        error(call("topic.list", {{"prefix", "camera/"}, {"cursor", "expired"}}), "invalid_cursor");
        error(call("operation.get", request("missing")), "operation_unknown");
        error(call("param.save", {{"appInstanceId", "old"}, {"operationId", "old"}}), "app_instance_changed");
        error(call("param.get", {{"name", "vinc.missing"}}), "param_not_found");
        error(call("module.start", {{"appInstanceId", app}, {"operationId", "none"}, {"type", "missing"}}),
              "module_type_not_found");
        error(call("module.command", request("missing")), "invalid_params");
        error(call("module.list", {{"includeSystem", "yes"}}), "invalid_params");
        error(call("module.list", {{"cursor", "invalid"}}), "invalid_cursor");
        error(call("module.health"), "invalid_params");
        error(call("module.health", {{"mid", 1}}), "invalid_params");
        error(call("module.health", {{"mid", "0"}}), "invalid_params");
        error(call("module.health", {{"mid", "01"}}), "invalid_params");
        error(call("module.health", {{"mid", std::to_string(max_mid + 1)}}), "invalid_params");
        error(call("module.health", {{"mid", "1"}, {"cursor", "invalid"}}), "invalid_params");
        error(call("module.health", {{"mid", "1"}, {"operationId", "extra"}}), "invalid_params");
        error(call("module.health", {{"mid", std::to_string(max_mid)}}), "module_not_found");
        error(call("topic.stats", {{"topic", "missing"}}), "topic_not_found");
        error(call("shell.execute"), "method_not_found");

        write(manager, "test_bool", false, true);
        write(manager, "test_i8", std::int8_t{}, -128);
        write(manager, "test_u8", std::uint8_t{}, 255u);
        write(manager, "test_i16", std::int16_t{}, -32768);
        write(manager, "test_u16", std::uint16_t{}, 65535u);
        write(manager, "test_i32", std::int32_t{}, INT32_MIN);
        write(manager, "test_u32", std::uint32_t{}, UINT32_MAX);
        write(manager, "test_i64", std::int64_t{}, "-9223372036854775808");
        write(manager, "test_u64", std::uint64_t{}, "18446744073709551615");
        write(manager, "test_float", 1.0f, "nan");
        write(manager, "test_double", 1.0, -0.0);
        write(manager, "test_text", std::string(), "a b");
        auto zero = request("test_double");
        zero.merge(Object{{"name", "vinc.test_double"}, {"type", "double"}, {"value", 0.0}});
        error(call("param.set", zero), "operation_conflict");
        auto bad = request("bad");
        bad.merge(Object{{"name", "vinc.test_i8"}, {"type", "int8"}, {"value", 128}});
        error(call("param.set", bad), "invalid_params");
        bad["type"] = "int16";
        result(call("param.set", bad));
        error(wait("bad"), "type_mismatch");

        // Deterministically fill the retained table without delaying workers or weakening limits.
        auto retained = service.journal_.at("test_text");
        constexpr std::size_t retention_capacity = 256;
        {
            std::lock_guard lock(service.mutex_);
            for (auto i = service.journal_.size(); i < retention_capacity; ++i) {
                service.journal_.emplace("retained-" + std::to_string(i), retained);
            }
            check(service.journal_.size() == retention_capacity, "exact retention boundary");
        }
        error(call("param.save", request("full")), "capacity_exceeded");
        check_health_at_capacity(manager, directory);
        result(call("operation.get", request("test_text")));
        {
            std::lock_guard lock(service.mutex_);
            check(service.journal_.size() == retention_capacity, "health changed retention");
            retained->expires = control::Clock::now();
        }
        error(call("operation.get", request("test_text")), "operation_unknown");
        result(call("app.shutdown", request("shutdown")));
        check(ManagerAccess::control_shutdown_requested(manager), "shutdown not signalled");
        error(call("param.save", request("closing")), "app_closing");
    }
};
}

int main() {
    try {
        vinc::test::plugin::Scope scope;
        scope.create();
        auto* service = vinc::test::plugin::take(vinc::detail::ManagerAccess::enable_control(*scope.manager, false));
        vinc::detail::ManagementTest{*service, {}}.run(*scope.manager, scope.directory);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return vinc::test::plugin::cleanup_failures == 0 ? 0 : 1;
}
