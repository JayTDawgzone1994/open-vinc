#include <vinc/module/base_module.hpp>
#include <vinc/module/detail/management.hpp>
#include <vinc_messages/int3.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
class CommandFixture final : public vinc::BaseModule<vinc::RunMode::Manual> {
    std::uint32_t count_ = 0;
    bool short_ = false;
    bool ignore_stop_ = false;
    std::vector<vinc::message_bus::Publisher<vinc::int3>> catalog_;

    vinc::Result<void> register_catalog() {
        // Place the last key just beyond four full Bus scan turns.
        constexpr std::size_t entries = 4 * 128 + 1;
        catalog_.reserve(entries);
        for (std::size_t index = 0; index < entries; ++index) {
            auto writer = context.advertise<vinc::int3>(
                "fixture/" + std::to_string(1000 + index),
                {.slots = 2, .max_message_bytes = 1024, .allocation = vinc::message_bus::Allocation::Lazy});
            if (!writer) {
                return std::unexpected(writer.error());
            }

            catalog_.push_back(std::move(*writer));
        }

        return {};
    }

public:
    CommandFixture() : BaseModule("controlled") {}

    vinc::Result<void> on_start(const std::vector<std::string>& args) override {
        if (args.size() > 1 && args[1] == "catalog") {
            return register_catalog();
        }

        short_ = args.size() > 1 && args[1] == "short";
        ignore_stop_ = args.size() > 1 && args[1] == "ignore-stop";
        if (short_) {
            constexpr std::size_t max_reason_bytes = 256;
            return context.health.report(vinc::Health::Healthy, std::string(max_reason_bytes, 's'));
        }

        return {};
    }

    vinc::Result<void> main() override {
        if (short_) {
            return {};
        }
        if (ignore_stop_) {
            // Force Manager escalation after the ordinary grace period.
            // Bound even a broken test's child lifetime.
            std::ofstream("ignoring-stop").put('1');
            std::this_thread::sleep_for(20s);
            return {};
        }
        return context.pumpLoop();
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        ++count_;
        if (args.size() > 1 && args[1] == "hold") {
            auto waiting = context.health.report(vinc::Health::Degraded, "holding");
            if (!waiting) {
                return std::unexpected(waiting.error());
            }

            std::ofstream("entered").put('1');
            const auto end = std::chrono::steady_clock::now() + 20s;
            while (context.living() && !std::filesystem::exists("release")) {
                if (std::chrono::steady_clock::now() >= end) {
                    return 1;
                }
                std::this_thread::sleep_for(5ms);
            }

            auto recovered = context.health.report(vinc::Health::Healthy);
            if (!recovered) {
                return std::unexpected(recovered.error());
            }
        }
        if (args.size() > 1 && args[1] == "oversize") {
            auto unavailable = context.health.report(vinc::Health::Unhealthy, "unavailable");
            if (!unavailable) {
                return std::unexpected(unavailable.error());
            }

            return vinc::CommandReply::success({{"value", std::string(9000, 'a')}});
        }
        if (args.size() > 1 && args[1] == "unprivileged") {
            // A user Host cannot grant itself the central role by sending an internal frame.
            auto admitted = vinc::detail::management_call(
                context, "control.discover", {}, std::chrono::steady_clock::now() + 3s);
            if (admitted) {
                std::ofstream("unauthorized").put('1');
            }
            return 1;
        }
        vinc::CommandArray copy;
        for (const auto& arg : args) {
            copy.emplace_back(arg);
        }
        return vinc::CommandReply::success({{"count", count_}, {"args", std::move(copy)}, {"max", UINT64_MAX}});
    }
};
}
REGISTER_MODULE(CommandFixture, "userExampleModule")
