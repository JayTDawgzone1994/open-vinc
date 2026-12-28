#include <vinc/vinc.hpp>
#include <vinc_messages/Reading.hpp>
#include <vinc_messages/test.hpp>
#include <charconv>
#include <iostream>
#include <map>
#include <optional>

namespace {
using Sample = vinc::Reading;
using namespace vinc::message_bus;

// Each command runs on this Module's single pump. Keep an owned image across
// unsubscribe and service restart to exercise the normal Module API.
class PeerProbe final : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
    std::optional<Publisher<Sample>> publisher_;
    std::optional<Publisher<vinc::test>> mismatch_;
    std::map<std::string, Subscriber<Sample>> readers_;
    std::unique_ptr<Sample> held_;
    std::uint64_t count_ = 0;

    static int report(const vinc::Error& error) {
        std::cout << "PROBE error " << vinc::error_to_string(error) << std::endl;
        return 1;
    }

    static void describe(const std::string& key, const Sample& image) {
        std::cout << "PROBE " << key << " " << image.topic_name() << " " << image.publisher_name()
                  << " " << image.data().value.get() << " source=" << image.publisher_instance()
                  << " utc=" << image.get_message_timestamp() << " local=" << image.get_message_monotonic_timestamp()
                  << std::endl;
    }

public:
    PeerProbe() : BaseModule("probe") {}

    vinc::Result<std::string> on_name(std::vector<std::string>& args) override {
        if (!args.empty() && args.back() == "second") {
            return "second";
        }
        return get_module_name();
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (!args.empty() && args.front() == get_module_name()) {
            args.erase(args.begin());
        }
        if (args.empty()) {
            return 1;
        }

        const auto& op = args.front();
        if (op == "source" && args.size() == 2) {
            auto result = context.advertise<Sample>(args[1], {.slots = 8, .max_message_bytes = 1024,
                                                             .allocation = Allocation::Lazy});
            if (!result) {
                return report(result.error());
            }

            publisher_.emplace(std::move(*result));
        } else if (op == "mismatch" && args.size() == 2) {
            auto result = context.advertise<vinc::test>(args[1]);
            if (!result) {
                return report(result.error());
            }

            mismatch_.emplace(std::move(*result));
        } else if (op == "clear") {
            mismatch_.reset();
            publisher_.reset();
        } else if (op == "sub" && args.size() == 3) {
            auto result = context.subscribe<Sample>(args[2], [this, key = args[1]](std::unique_ptr<Sample> sample) {
                ++count_;
                describe(key, *sample);
                held_ = std::move(sample);
            });
            if (!result) {
                return report(result.error());
            }

            readers_.emplace(args[1], std::move(*result));
        } else if (op == "drop" && args.size() == 2 && readers_.contains(args[1])) {
            auto closed = readers_.at(args[1]).close();
            if (!closed) {
                return report(closed.error());
            }

            readers_.erase(args[1]);
        } else if (op == "last" && args.size() == 2 && readers_.contains(args[1])) {
            auto last = readers_.at(args[1]).get_last();
            if (!last) {
                return report(last.error());
            }

            describe("last", **last);
        } else if (op == "held" && held_) {
            describe("held", *held_);
        } else if (op == "send" && args.size() == 2 && publisher_) {
            auto sample = vinc::make_message<Sample>();
            std::uint64_t number = 0;
            const auto end = args[1].data() + args[1].size();
            const auto parsed = std::from_chars(args[1].data(), end, number);
            if (parsed.ec != std::errc{} || parsed.ptr != end) {
                return 1;
            }

            sample->data().value = number;
            auto result = publisher_->push(*sample);
            if (!result) {
                return report(result.error());
            }
            std::cout << "PROBE sent=" << (*result == PublishStatus::Published) << std::endl;
        } else if (op == "count") {
            std::cout << "PROBE callbacks=" << count_ << std::endl;
        } else {
            return 1;
        }

        std::cout << "PROBE ok " << op << std::endl;
        return 0;
    }
};
}
REGISTER_MODULE(PeerProbe, "PeerProbe")
