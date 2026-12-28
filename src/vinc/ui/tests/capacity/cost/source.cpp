#include <vinc/vinc.hpp>
#include <vinc_messages/CostSample.hpp>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr std::size_t sample_count = 128;
constexpr std::size_t expanded_count = 257;
constexpr std::uint32_t slots = 2;
constexpr std::uint64_t slot_bytes = 4096;

class CostSource final : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
    // Keep one retained message per Topic. No periodic publishing during sampling.
    std::vector<vinc::message_bus::Publisher<vinc::CostSample>> publishers_;

public:
    CostSource() : BaseModule("costPublisher") {
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (args.size() == 2 && args.back() == "ping") {
            return 0;
        }

        if (args.size() == 2 && args.back() == "expand") {
            auto added = populate(expanded_count);
            if (!added) {
                std::cout << "EXPAND_FAILED " << vinc::error_to_string(added.error()) << std::endl;
                return 1;
            }

            return 0;
        }

        return 1;
    }

    vinc::Result<void> on_start(const std::vector<std::string>&) override {
        return populate(sample_count);
    }

private:
    vinc::Result<void> populate(std::size_t topic_count) {
        auto sample = vinc::make_message<vinc::CostSample>();
        std::vector<std::uint8_t> image;
        auto encoded = sample->serialize(image);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }

        publishers_.reserve(topic_count);
        for (std::size_t index = publishers_.size(); index < topic_count; ++index) {
            auto publisher = context.advertise<vinc::CostSample>("cost/t" + std::to_string(index),
                {.slots = slots, .max_message_bytes = slot_bytes});
            if (!publisher) {
                return std::unexpected(publisher.error());
            }

            sample->data().sequence = index;
            auto published = publisher->push(*sample);
            if (!published) {
                return std::unexpected(published.error());
            }

            publishers_.push_back(std::move(*publisher));
        }

        std::cout << "COST_READY topics=" << publishers_.size() << " image=" << image.size() << std::endl;
        return {};
    }
};
}

REGISTER_MODULE(CostSource, "costSource")
