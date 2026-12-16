#include <vinc/module/detail/instance.hpp>
#include <vinc/module/error.hpp>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <thread>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr auto gate_timeout = 20s;
constexpr auto gate_poll = 5ms;
constexpr int admission_failed = 1;
constexpr int fixture_failed = 2;
std::string_view requested_phase;

int report_error(const vinc::Error& error) {
    using vinc::module_system::ErrorCode;
    using vinc::module_system::ErrorOperation;
    if (error.is(ErrorCode::InstanceRunning) && error.is_operation(ErrorOperation::OpenInstance)) {
        std::cout << "rejected same-name\n";
    }
    if (error.is(ErrorCode::InvalidInstanceJournal) && error.is_operation(ErrorOperation::CleanInstance)) {
        std::cout << "rejected invalid-journal\n";
    }

    if (error.is(ErrorCode::InvalidInstanceJournal) && error.is_operation(ErrorOperation::OpenInstance)) {
        std::cout << "rejected unsafe-root\n";
    }

    std::cout << "error " << error.code << ' ' << error.operation << ' ' << error.native.code
              << ' ' << vinc::error_to_string(error) << std::endl;
    return admission_failed;
}

bool isolated_root() {
    // Refuse accidental invocation against the developer's real journal.
#ifdef _WIN32
    const auto base = fs::temp_directory_path();
#else
    const auto* home = std::getenv("HOME");
    if (!home) {
        return false;
    }

    const fs::path base(home);
#endif
    return base.is_absolute() && fs::equivalent(base, fs::current_path()) &&
           fs::is_regular_file("journal.fixture");
}
}

namespace vinc::detail {
void journal_test_gate(std::string_view phase, const fs::path& path) {
    if (requested_phase != phase) {
        return;
    }

    // Each worker stops at most once, even during multi-record recovery.
    requested_phase = {};
    std::cout << "gate " << phase << ' ' << path << std::endl;
    if (!fs::create_directory("paused")) {
        std::cerr << "gate already occupied\n";
        std::exit(fixture_failed);
    }

    const auto deadline = std::chrono::steady_clock::now() + gate_timeout;
    while (!fs::exists("resume")) {
        if (std::chrono::steady_clock::now() >= deadline) {
            std::cerr << "gate timeout " << phase << '\n';
            std::exit(fixture_failed);
        }

        std::this_thread::sleep_for(gate_poll);
    }
}
}

int main(int argc, char** argv) {
    if (argc != 4 || !isolated_root()) {
        std::cerr << "Use instance_journal.py with a private working directory.\n";
        return fixture_failed;
    }

#ifndef _WIN32
    // Exercise an ordinary umask even if the test launcher uses a stricter one.
    constexpr mode_t ordinary_mask = 0022;
    umask(ordinary_mask);
#endif
    requested_phase = argv[2];
    const auto start = std::chrono::steady_clock::now();
    auto instance = vinc::detail::Instance::create(argv[1]);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "admission_us " << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()
              << std::endl;
    if (!instance) {
        return report_error(instance.error());
    }

    const auto& journal = (*instance)->journal();
    std::cout << "epoch " << journal.filename().string() << std::endl;
    if (std::string_view(argv[3]) == "reserve") {
        // Simulate an interruption between name reservation and OS create.
        auto memory = (*instance)->reserve();
        if (!memory) {
            return report_error(memory.error());
        }

        auto notification = (*instance)->reserve_notification();
        if (!notification) {
            return report_error(notification.error());
        }

        std::cout << "records " << *memory << ' ' << *notification << std::endl;
    }

    vinc::detail::journal_test_gate("admitted", journal);
    return 0;
}
