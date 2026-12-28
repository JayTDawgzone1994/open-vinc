#include <vinc/module/detail/contract_report.hpp>
#include <vinc/module/detail/health_record.hpp>
#include <vinc/module/error.hpp>
#include <vinc/osal/path.hpp>
#include <vinc/osal/process.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace vinc;
using Storage = detail::ContractReportStorage;
using Clock = std::chrono::steady_clock;
constexpr auto child_timeout = std::chrono::seconds{8};
constexpr MID fixture_mid = 123;
constexpr int interrupted = 17;

void check(bool condition, const char* reason) {
    if (!condition) {
        throw std::runtime_error(reason);
    }
}

template<class T>
T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
    return std::move(*result);
}

void interrupt_writer(const std::string& name) {
    auto child = take(Storage::open(name, fixture_mid));
    check(bool(child->publish_health(Health::Degraded, "last_complete")), "child commit");

    // Independently address the inactive bank in the v2 wire fixture. Die
    // after a partial change, before publishing a revision or running cleanup.
    constexpr std::size_t offset = 1336;
    constexpr auto access = osal::SharedMemoryAccess::ReadWrite;
    auto memory = take(osal::SharedMemory::open(name, access));
    auto mapping = take(memory.map(offset + sizeof(detail::HealthRecord), access));
    auto bytes = take(mapping.writable_bytes());
    // Storage already constructed the two aligned slots in this shared mapping.
    auto& record = *reinterpret_cast<detail::HealthRecord*>(bytes.data() + offset);
    auto& slot = record.slots[(osal::shared_load(record.revision) + 1) % record.slots.size()];
    osal::shared_store(slot.level, static_cast<std::uint32_t>(Health::Unhealthy));
    osal::shared_store(slot.length, HealthReport::reason_capacity);
    osal::shared_store(slot.words[0], UINT64_MAX);
    std::_Exit(interrupted);
}

void interrupted_write(Storage& central) {
    osal::SpawnOptions options;
    options.executable = take(osal::executable_path());
    options.arguments = {central.name()};
    auto service = take(osal::ProcessService::create());
    auto child = take(service.spawn(options));
    const auto result = child.wait_until(Clock::now() + child_timeout);
    if (!result) {
        (void)child.terminate();
    }
    check(bool(service.shutdown_until(Clock::now() + child_timeout)), "process cleanup");
    check(result && result->kind == osal::ExitKind::Code && result->value == interrupted, "child interruption");
    const auto observed = central.health();
    check(observed.level == Health::Degraded && observed.reason() == "last_complete", "lost committed state");
    check(!take(central.read_after_exit()), "partial health update produced a fatal report");
}

void boundaries(Storage& central, Storage& host) {
    const auto empty = central.health();
    check(empty.level == Health::Unknown && !empty.changed_ago_ms(), "initial report");
    check(!central.publish_health(Health::Healthy, "wrong_side"), "central cannot report");
    check(bool(host.publish_health(Health::Unknown, {})), "explicit unknown");
    check(central.health().revision == 1 && central.health().changed_ago_ms().has_value(), "explicit timestamp");
    const auto reason = std::string(253, 'a') + "\xe6\xba\x90";
    check(bool(host.publish_health(Health::Healthy, reason)), "maximum UTF-8");
    const auto first = central.health();
    check(first.revision == 2 && first.reason() == reason, "exact reason");
    check(bool(host.publish_health(Health::Healthy, reason)), "duplicate report");
    const auto reject = [&](Health level, std::string_view value) {
        auto result = host.publish_health(level, value);
        check(!result && result.error().is(module_system::ErrorCode::InvalidArgument), "invalid report accepted");
    };
    reject(Health::Healthy, reason + "a");
    reject(Health::Unhealthy, std::string_view{"x\0y", 3});
    reject(Health::Unknown, "\xc0\x80");
    reject(Health::Degraded, "\xe6\xba");
    reject(static_cast<Health>(4), "invalid");
    const auto last = central.health();
    check(first.revision == last.revision && first.changed_at_ns == last.changed_at_ns &&
        last.reason() == reason && last.level == first.level, "duplicate or failed report changed history");
    check(bool(host.publish_health(Health::Healthy, {})) && central.health().reason().empty(), "clear reason");
}

void contention(Storage& central, Storage& host) {
    constexpr unsigned thread_count = 4;
    constexpr unsigned updates = 3000;
    std::atomic<unsigned> done{};
    std::atomic<bool> failed{};
    const std::array<std::string, thread_count> values{
        std::string(256, 'u'), std::string(127, 'h'), std::string(255, 'd'), std::string(192, 'f')};
    // Join even on test failure before destroying the data captured by reference.
    std::vector<std::jthread> writers;
    check(bool(host.publish_health(Health::Unknown, values[0])), "seed");
    for (unsigned index = 0; index < thread_count; ++index) {
        writers.emplace_back([&, index] {
            for (unsigned step = 0; step < updates; ++step) {
                const auto choice = (step + index) % thread_count;
                if (!host.publish_health(static_cast<Health>(choice), values[choice])) {
                    failed = true;
                    break;
                }
            }
            ++done;
        });
    }

    std::uint64_t previous = 0;
    do {
        const auto report = central.health();
        if (!report.revision) {
            check(report.level == Health::Unknown && report.reason().empty(), "contention fallback");
            continue;
        }
        const auto index = static_cast<std::size_t>(report.level);
        check(report.revision >= previous && index < values.size() &&
            report.reason() == values[index], "torn health report");
        previous = report.revision;
    } while (done != thread_count);
    check(!failed && central.health().revision > updates, "concurrent reports");
}

template<class Operation>
void measure(const char* name, Operation operation) {
    constexpr unsigned samples = 30000;
    const auto begin = Clock::now();
    for (unsigned i = 0; i < samples; ++i) {
        operation(i);
    }
    const auto elapsed = std::chrono::duration<double, std::nano>(Clock::now() - begin);
    std::cout << name << "_mean_ns=" << elapsed.count() / samples << '\n';
}

void costs(Storage& central, Storage& host) {
    std::cout << "extra_bytes_per_mid=" << sizeof(detail::HealthRecord) << '\n';
    measure("fatal_state_read", [&](unsigned) { check(bool(central.observe_state()), "state"); });
    measure("duplicate", [&](unsigned) { check(bool(host.publish_health(Health::Healthy, "ready")), "repeat"); });
    measure("change", [&](unsigned i) {
        const auto level = i % 2 ? Health::Healthy : Health::Degraded;
        check(bool(host.publish_health(level, "source")), "update");
    });
    measure("snapshot", [&](unsigned) { check(central.health().reason() == "source", "snapshot"); });
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2) {
            interrupt_writer(argv[1]);
        }

        const auto name = "healthtest_" + std::to_string(std::random_device{}());
        auto central = take(Storage::create(name, fixture_mid));
        auto host = take(Storage::open(name, fixture_mid));
        boundaries(*central, *host);
        contention(*central, *host);
        costs(*central, *host);
        check(bool(host->close()), "host close");
        interrupted_write(*central);
        check(bool(central->close()), "central close");
        check(!osal::SharedMemory::open(name, osal::SharedMemoryAccess::ReadWrite), "name retained");
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
    return 0;
}
