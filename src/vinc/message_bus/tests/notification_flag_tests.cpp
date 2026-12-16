#include <vinc/message_bus/detail/notifications.hpp>
#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <vinc/osal/process.hpp>

#ifndef VINC_MESSAGE_BUS_TESTING
#error "The interrupted writer needs the test-only notification hook."
#endif

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace vinc::message_bus::detail;
using namespace vinc::osal;
constexpr auto timeout = 10s;
constexpr std::uint64_t generation = 17;
constexpr std::size_t rounds = 2000;
constexpr int interrupted_code = 73;

void check(bool ok, const char* why) {
    if (!ok) {
        throw std::runtime_error(why);
    }
}

template<class T>
T take(vinc::Result<T> result) {
    if (!result) {
        throw std::runtime_error(vinc::error_to_string(result.error()));
    }
    return std::move(*result);
}

void await(SharedWord& signal, std::uint64_t ticket) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (shared_load(signal) != ticket) {
        check(std::chrono::steady_clock::now() < end, "cross-process gate");
        std::this_thread::yield();
    }
}

// The barrier belongs to the fixture, never to a production notification flag.
struct Barrier {
    SharedWord start;
    SharedWord done;
    SharedWord claimed;
};

void writer(NotificationFlag& flag, Barrier& barrier) {
    for (std::size_t turn = 1; turn <= rounds; ++turn) {
        await(barrier.start, turn);
        shared_store(barrier.claimed, flag.should_notify());
        shared_store(barrier.done, turn);
    }
}

bool interrupt_before_signal = false;

void interrupted_writer(const std::string& mapping, const std::string& endpoint) {
    auto totals = std::make_shared<NotificationTotals>();
    auto writer = std::make_shared<NotificationFlagWriter>(generation, totals);
    check(writer->install(mapping).has_value() && !totals->value.degraded, "writer mapping");
    NotificationDestination route({generation, endpoint}, totals, writer);
    route.reopen(std::chrono::steady_clock::now());
    check(!route.diagnostics().degraded, "writer route");
    interrupt_before_signal = true;
    route.notify(std::chrono::steady_clock::now(), NotificationReason::Publication);
    throw std::runtime_error("writer never reached the OS signal");
}

void exercise(const std::filesystem::path& executable) {
    std::optional<NameCleanupFailure> cleanup;
    auto owner = take(NotificationFlagMapping::create(generation, {}, cleanup));
    auto& flag = owner->flag();
    auto foreign = NotificationFlagMapping::open(generation + 1, owner->name());
    check(!foreign && foreign.error().is(vinc::message_bus::ErrorCode::InvalidData), "foreign owner accepted");

    // Corrupt the signature before sharing with any other process.
    shared_store(flag.format, 0);
    auto invalid = NotificationFlagMapping::open(generation, owner->name());
    check(!invalid && invalid.error().is(vinc::message_bus::ErrorCode::InvalidData), "foreign format accepted");
    shared_store(flag.format, NotificationFlag::signature);

    auto totals = std::make_shared<NotificationTotals>();
    NotificationFlagWriter route(generation, totals);
    check(route.install(owner->name()).has_value(), "route registration");
    auto conflict = route.install(shared_name('g'));
    check(!conflict && conflict.error().is(vinc::message_bus::ErrorCode::Protocol), "route name changed");

    check(flag.should_notify() && flag.should_notify(), "unconfirmed receiver suppressed a wake");
    flag.begin_scan();
    check(flag.should_notify() && !flag.should_notify(), "duplicate notification");
    flag.begin_scan();
    check(flag.should_notify(), "a new round did not rearm notification");
    flag.disable();
    check(flag.should_notify() && flag.should_notify(), "stale pending after loop exit");

    const auto name = shared_name('g');
    auto memory = take(SharedMemory::create(name, sizeof(Barrier)));
    struct Cleanup {
        std::string name;
        ~Cleanup() {
            (void)SharedMemory::unlink_name(name);
        }
    } remove{name};
    auto mapping = take(memory.map(sizeof(Barrier), SharedMemoryAccess::ReadWrite));
    // OSAL maps aligned, writable shared pages. Construct once before spawning.
    auto* barrier = ::new (take(mapping.writable_bytes()).data()) Barrier{};
    auto service = take(ProcessService::create());
    SpawnOptions child;
    child.executable = executable;
    child.arguments = {owner->name(), name};
    auto process = take(service.spawn(child));
    try {
        for (std::size_t turn = 1; turn <= rounds; ++turn) {
            flag.begin_scan();
            shared_store(barrier->start, turn);
            const bool local = flag.should_notify();
            await(barrier->done, turn);
            const bool remote = shared_load(barrier->claimed) != 0;
            check(local != remote, "expected exactly one notification owner per scan");
        }
        auto status = take(process.wait_until(std::chrono::steady_clock::now() + timeout));
        check(status.kind == ExitKind::Code && !status.value, "remote writer");
    } catch (...) {
        (void)process.terminate();
        (void)process.wait_until(std::chrono::steady_clock::now() + timeout);
        throw;
    }

    // Force the owner to exit between the atomic claim and the OS call.
    flag.begin_scan();
    const auto endpoint = shared_name('n');
    auto receiver = take(NotificationReceiver::create(endpoint));
    struct EndpointCleanup {
        const std::string& name;
        ~EndpointCleanup() {
            (void)NotificationReceiver::unlink_name(name);
        }
    } unlink{endpoint};
    auto sender = take(NotificationSender::open(endpoint));
    child.arguments = {"interrupt", owner->name(), endpoint};
    auto interrupted = take(service.spawn(child));
    auto status = interrupted.wait_until(std::chrono::steady_clock::now() + timeout);
    if (!status) {
        (void)interrupted.terminate();
        (void)interrupted.wait_until(std::chrono::steady_clock::now() + timeout);
        throw std::runtime_error("interrupted writer deadline");
    }
    check(status->kind == ExitKind::Code && status->value == interrupted_code, "writer did not own the wake");
    check(receiver.wait_until(std::chrono::steady_clock::now() + timeout).has_value(), "missing route catch-up");
    check(!flag.should_notify(), "claim was not shared");
    auto missed = receiver.wait_until(std::chrono::steady_clock::now() + vinc::config::module_pump_idle_interval);
    check(!missed && missed.error().is(ErrorCode::Timeout), "unexpected publication wake");
    flag.begin_scan();
    check(flag.should_notify() && sender.notify().has_value(), "fallback scan did not rearm");
    check(receiver.wait_until(std::chrono::steady_clock::now() + timeout).has_value(), "missing recovery wake");

    auto old = take(NotificationFlagMapping::open(generation, owner->name()));
    owner.reset();
    auto next = take(NotificationFlagMapping::create(generation + 1, {}, cleanup));
    next->flag().begin_scan();
    old->flag().begin_scan();
    check(old->flag().should_notify() && next->flag().should_notify(), "stale writer crossed generations");
}
}

namespace vinc::message_bus::detail::testing {
// Terminate only this spawned fixture after a real claim, before notify().
Result<void> notification_notify(osal::NotificationSender& sender, std::uint64_t) {
    if (interrupt_before_signal) {
        std::_Exit(interrupted_code);
    }
    return sender.notify();
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "interrupt") {
            interrupted_writer(argv[2], argv[3]);
        } else if (argc == 3) {
            auto view = take(NotificationFlagMapping::open(generation, argv[1]));
            auto memory = take(SharedMemory::open(argv[2], SharedMemoryAccess::ReadWrite));
            auto mapping = take(memory.map(sizeof(Barrier), SharedMemoryAccess::ReadWrite));
            // The parent constructed this aligned fixture before spawn.
            auto* barrier = reinterpret_cast<Barrier*>(take(mapping.writable_bytes()).data());
            writer(view->flag(), *barrier);
        } else {
            exercise(std::filesystem::absolute(argv[0]));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
