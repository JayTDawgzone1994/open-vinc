#include "../../param/tests/support.hpp"
#include <vinc/module/detail/message_bus_settings.hpp>
#include <vinc/module/detail/instance.hpp>
#include <vinc/module/detail/lock_registry.hpp>
#include <vinc/param/detail/persistence.hpp>
#include <vinc/module/error.hpp>
#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <iostream>

namespace vinc::param::detail {
struct ParamManagerTestAccess {
    static Result<void> exhaust_versions(ParamManager& manager) {
        return manager.call([&manager]() -> Result<void> {
            manager.live_.revision = UINT64_MAX;
            return {};
        });
    }

    static void close_admission(ParamManager& manager) {
        std::lock_guard lock(manager.mutex_);
        manager.closing_ = true;
    }
};
}

namespace {
using namespace vinc;
using namespace param_test;
constexpr std::uint32_t changed_slots = 7;
constexpr std::uint64_t changed_bytes = 2048;
constexpr char slots_name[] = "vinc.pub_default_slots";
constexpr char bytes_name[] = "vinc.pub_default_message_bytes";
constexpr char budget_name[] = "vinc.message_bus_max_shared_bytes";

struct Fixture {
    Directory directory;
    std::shared_ptr<detail::Instance> instance = take(detail::Instance::create(unique_name()));
    detail::LockRegistry locks{instance};
    std::unique_ptr<param::detail::ParamManager> params;
    std::unique_ptr<detail::MessageBusSettings> defaults;

    explicit Fixture(message_bus::Limits limits = {}) {
        const auto lock = take(locks.create());
        auto storage = take(param::detail::Storage::create(instance, lock.name, lock.id));
        params = take(param::detail::ParamManager::create(std::move(storage)));
        defaults = std::make_unique<detail::MessageBusSettings>(*params, limits);
    }

    auto file() const {
        return directory.path / "params.toml";
    }

    void start() {
        take(params->configure(file()));
        take(defaults->initialize());
    }

    void set(std::uint32_t slots, std::uint64_t bytes) {
        take(params->set_framework("pub_default_slots", slots));
        take(params->set_framework("pub_default_message_bytes", bytes));
    }
};

void check_values(message_bus::detail::PublisherDefaults actual, std::uint32_t slots, std::uint64_t bytes) {
    check(actual.slots == slots && actual.max_message_bytes == bytes, "effective defaults differ");
}

void registration_and_persistence() {
    Fixture fixture;
    param::detail::SavedMap saved{
        {slots_name, {config::message_bus_default_slots, changed_slots}},
        {bytes_name, {config::message_bus_default_message_bytes, changed_bytes}}
    };
    {
        param::detail::Persistence writer;
        take(writer.load(fixture.file()));
        take(writer.write(saved));
    }
    fixture.start();
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    const auto values = take(fixture.params->read_current({slots_name, bytes_name, "vinc.message_bus_max_topics", budget_name}));
    for (const auto& [name, entry] : values) {
        check(entry.permission == param::Permission::Limited && entry.restart_hint == param::RestartHint::None,
              "framework defaults are Limited and do not require restart");
    }
    check(values.at(slots_name).default_value == param::Value(config::message_bus_default_slots),
          "saved override is not a new registered default");
    check(values.at(bytes_name).default_value == param::Value(config::message_bus_default_message_bytes),
          "saved byte override preserves the code default");
    check(values.at("vinc.message_bus_max_topics").default_value == param::Value(std::uint32_t{0}),
          "distinct Topic counts default to unlimited uint32");
    for (const auto* invalid : {"-1", "4294967296"}) {
        auto rejected = fixture.params->command({"set", "vinc.message_bus_max_topics", invalid});
        check(!rejected, "invalid uint32 Topic limit accepted");
    }
    check(take(fixture.defaults->read_topic_limit()) == 0, "invalid edits changed the effective Topic limit");
    check(values.at(budget_name).default_value == param::Value(std::uint64_t{0}), "default shared quota is uint64 zero");
    for (const auto* invalid : {"-1", "18446744073709551616"}) {
        check(!fixture.params->command({"set", budget_name, invalid}), "invalid uint64 budget accepted");
    }
    take(fixture.params->set_framework("message_bus_max_shared_bytes", UINT64_MAX));
    check(take(fixture.defaults->read_shared_budget()) == UINT64_MAX, "maximum uint64 quota is valid");

    auto independent = take(fixture.params->read_current({slots_name}));
    independent.at(slots_name).value = std::uint32_t{99};
    check(take(take(fixture.params->read_current({slots_name})).at(slots_name).get<std::uint32_t>()) == changed_slots,
          "framework reads return independent copies");
    const auto missing = fixture.params->read_current({"vinc.missing"});
    check(!missing && missing.error().is(param::ErrorCode::NotFound), "missing names remain errors");
    const auto foreign_write = fixture.params->set_framework("camera.gain", std::int32_t{1});
    check(!foreign_write && foreign_write.error().is(param::ErrorCode::InvalidName),
          "framework consumer writes use central short names only");

    fixture.set(changed_slots + 1, changed_bytes * 2);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots + 1, changed_bytes * 2);
    {
        param::detail::Persistence reader;
        const auto unchanged = take(reader.load(fixture.file()));
        check(unchanged.at(slots_name).value == param::Value(changed_slots), "live edits do not implicitly save");
    }
    take(fixture.params->command({"save"}));
    fixture.defaults.reset();
    fixture.params.reset();

    Fixture restarted;
    std::filesystem::copy_file(fixture.file(), restarted.file());
    restarted.start();
    check_values(take(restarted.defaults->read_publisher_defaults()), changed_slots + 1, changed_bytes * 2);
    check(take(restarted.defaults->read_shared_budget()) == UINT64_MAX, "saved quota restored on restart");
    check(take(restarted.params->read_current({budget_name})).at(budget_name).default_value == param::Value(std::uint64_t{0}),
          "saved override preserves unlimited code default");
}

void invalid_values_restore_effective_pair() {
    Fixture fixture;
    fixture.start();
    fixture.set(changed_slots, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    fixture.set(0, changed_bytes * 2);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    auto values = take(fixture.params->read_current({slots_name, bytes_name}));
    check(take(values.at(slots_name).get<std::uint32_t>()) == changed_slots &&
          take(values.at(bytes_name).get<std::uint64_t>()) == changed_bytes,
          "invalid candidate restores the last effective pair, not code defaults");
    std::uint64_t diagnostic_cursor = 0;
    check(fixture.params->diagnostic(diagnostic_cursor).contains("Param restored; not saved"),
          "rejection reports correction without claiming persistence");

    fixture.set(changed_slots, 0);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    fixture.set(changed_slots, UINT64_MAX);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    fixture.set(message_bus::detail::maximum_ring_buffer_slots + 1, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    // Individually valid fields whose aligned product cannot be represented.
    fixture.set(message_bus::detail::maximum_ring_buffer_slots,
        UINT64_MAX / message_bus::detail::maximum_ring_buffer_slots + 1);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);

    fixture.set(1, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), 1, changed_bytes);
    fixture.set(0, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), 1, changed_bytes);
    check(take(take(fixture.params->read_current({slots_name})).at(slots_name).get<std::uint32_t>()) == 1,
          "one remains a valid requested count; Bus alone normalizes it to two");
}

void initial_invalid_and_failed_correction() {
    Fixture fixture;
    fixture.start();
    fixture.set(0, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), config::message_bus_default_slots,
                 config::message_bus_default_message_bytes);
    fixture.set(changed_slots, changed_bytes);
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    fixture.set(0, changed_bytes);
    // Exhaustion is an existing deterministic publication failure, not a new
    // production hook or a sleep-based race with the correction worker.
    take(param::detail::ParamManagerTestAccess::exhaust_versions(*fixture.params));
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    check(take(take(fixture.params->read_current({slots_name})).at(slots_name).get<std::uint32_t>()) == 0,
          "failed correction does not pretend to have changed Param");
    std::uint64_t cursor = 0;
    check(fixture.params->diagnostic(cursor).contains("Param correction failed"),
          "failed correction retains a diagnostic while valid settings survive");
}

void failed_read_is_not_a_default() {
    Fixture fixture;
    fixture.start();
    take(fixture.defaults->read_publisher_defaults());
    param::detail::ParamManagerTestAccess::close_admission(*fixture.params);
    const auto failed_limit = fixture.defaults->read_topic_limit();
    check(!failed_limit && failed_limit.error().is(module_system::ErrorCode::ParamFailed),
          "an unreadable Topic limit must not be treated as zero");
    const auto failed_budget = fixture.defaults->read_shared_budget();
    check(!failed_budget && failed_budget.error().is(module_system::ErrorCode::ParamFailed),
          "an unreadable shared quota must not be treated as zero");
    const auto failed = fixture.defaults->read_publisher_defaults();
    check(!failed && failed.error().is(module_system::ErrorCode::ParamFailed) &&
          failed.error().is_operation(module_system::ErrorOperation::AccessParam),
          "read failure propagates instead of silently using code defaults");
}

void completed_registration_can_be_confirmed() {
    Fixture fixture;
    take(fixture.params->register_framework("pub_default_slots", config::message_bus_default_slots));
    take(fixture.params->set_framework("pub_default_slots", changed_slots));
    // Same state as a committed registration whose caller did not observe
    // completion. Confirmation must preserve live edits and register the rest.
    take(fixture.defaults->initialize());
    check_values(take(fixture.defaults->read_publisher_defaults()), changed_slots, config::message_bus_default_message_bytes);
    take(fixture.defaults->initialize());

    Fixture collision;
    take(collision.params->register_framework("pub_default_slots", changed_slots));
    const auto rejected = collision.defaults->initialize();
    check(!rejected && rejected.error().is(module_system::ErrorCode::ParamFailed),
          "a conflicting central declaration is not silently accepted or overwritten");
}

void quota_does_not_repair_dimensions() {
    Fixture first;
    Fixture second;
    first.start();
    second.start();
    first.set(changed_slots, changed_bytes);
    take(first.params->set_framework("message_bus_max_shared_bytes", std::uint64_t{1}));
    check_values(take(first.defaults->read_publisher_defaults()), changed_slots, changed_bytes);
    check(take(first.defaults->read_shared_budget()) == 1, "tiny quota retained without repair");
    check(take(second.defaults->read_shared_budget()) == 0, "App budgets are independent");
    const auto values = take(first.params->read_current({slots_name, bytes_name}));
    check(take(values.at(bytes_name).get<std::uint64_t>()) == changed_bytes, "valid defaults not rewritten");
    param::detail::Persistence persisted;
    check(take(persisted.load(first.file())).at(budget_name).value == param::Value(std::uint64_t{0}),
          "live budget edit does not implicitly save");
}
}

int main() {
    try {
        registration_and_persistence();
        quota_does_not_repair_dimensions();
        invalid_values_restore_effective_pair();
        initial_invalid_and_failed_correction();
        failed_read_is_not_a_default();
        completed_registration_can_be_confirmed();
        std::cout << "PASS: Publisher Param defaults, copies, restoration, persistence and failures\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
