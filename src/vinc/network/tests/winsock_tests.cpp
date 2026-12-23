// This process has no socket owners outside the test under observation.
#include "transport_support.hpp"

#include <algorithm>
#include <thread>

namespace {
constexpr auto sample_interval = 5ms;
constexpr auto baseline_window = 100ms;
constexpr unsigned restart_rounds = 20;

void check_retained_socket() {
    const auto before = native_resource_count();
    {
        const auto held = open_unbound_socket();
        require(native_resource_count() > before, "one retained socket went undetected");
    }

    require(native_resource_count() <= before, "control socket was not released");
}

void transport_cycle() {
    Transport app;
    take(app.start(loopback, 0), "start transport for Winsock shutdown");
    require(app.discovering(), "discovery unavailable during Winsock shutdown test");
}

std::size_t shutdown_baseline() {
    transport_cycle();
    require_winsock_stopped();

    // The last connect event can outlive cleanup even during warm-up.
    // Use the lowest observation rather than trusting the first sample.
    auto lowest = native_resource_count();
    const auto deadline = Clock::now() + baseline_window;
    while (Clock::now() < deadline) {
        std::this_thread::sleep_for(sample_interval);
        lowest = std::min(lowest, native_resource_count());
    }

    return lowest;
}

void check_winsock_shutdown() {
    const auto before = shutdown_baseline();
    for (unsigned round = 0; round < restart_rounds; ++round) {
        transport_cycle();
        require_winsock_stopped();
    }

    // Only final Winsock shutdown may need to wait for event retirement.
    const auto deadline = Clock::now() + wait_budget;
    const auto immediate = native_resource_count();
    auto after = immediate;
    while (after > before && Clock::now() < deadline) {
        std::this_thread::sleep_for(sample_interval);
        after = native_resource_count();
    }

    std::cout << "Winsock restarts=" << restart_rounds << " handles before=" << before
              << " immediate=" << immediate << " after=" << after << '\n';
    require(after <= before, "native handles still live after Winsock shutdown");
}
}

int main() {
    try {
        require_winsock_stopped();
        run_with_stable_socket_runtime(check_retained_socket);
        check_winsock_shutdown();
        std::cout << "PASS: retained socket detected and complete Winsock shutdown verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
