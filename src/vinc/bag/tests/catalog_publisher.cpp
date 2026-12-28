#include <vinc/module/base_module.hpp>
#include <vinc_messages/Frame.hpp>
#include <algorithm>
#include <stdexcept>

namespace {
using namespace vinc;

class CatalogPublisher final : public BaseModule<RunMode::FrameworkLoop> {
    static constexpr std::uint32_t slots = 2;
    static constexpr std::uint64_t image_bytes = 4096;
    std::vector<message_bus::Publisher<Frame>> publishers_;

    Result<void> add() {
        auto publisher = context.advertise<Frame>("catalog/" + std::to_string(publishers_.size()),
            {.slots = slots, .max_message_bytes = image_bytes, .allocation = message_bus::Allocation::Lazy});
        if (!publisher) {
            return std::unexpected(publisher.error());
        }

        publishers_.push_back(std::move(*publisher));
        return {};
    }

public:
    CatalogPublisher() : BaseModule("catalog") {
    }

    Result<void> on_start(const std::vector<std::string>& args) override {
        const auto count = std::stoul(args.at(0));
        while (publishers_.size() < count) {
            auto added = add();
            if (!added) {
                return added;
            }
        }
        return {};
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        const auto& action = args.at(0);
        if (action == "add") {
            auto added = add();
            if (!added) {
                return std::unexpected(added.error());
            }
            return 0;
        }
        if (action == "remove") {
            auto closed = publishers_.back().close();
            if (!closed) {
                return std::unexpected(closed.error());
            }

            publishers_.pop_back();
            return 0;
        }
        if (action == "active") {
            return static_cast<std::int32_t>(std::count_if(publishers_.begin(), publishers_.end(),
                [](const auto& publisher) {
                    return publisher.has_subscribers();
                }));
        }
        if (action == "recording") {
            auto readers = context.subscribers_info("catalog/" + args.at(1));
            if (!readers) {
                return std::unexpected(readers.error());
            }
            return readers->size() == 1 && readers->front().module_name == "recorder" ? 1 : 0;
        }
        if (action == "send") {
            auto frame = make_message<Frame>();
            const auto begin = std::stoul(args.at(1));
            const auto end = std::stoul(args.at(2));
            for (auto index = begin; index < end; ++index) {
                frame->data().sequence = index;
                auto sent = publishers_.at(index).push(*frame);
                if (!sent) {
                    return std::unexpected(sent.error());
                }
                if (*sent != message_bus::PublishStatus::Published) {
                    throw std::runtime_error("catalog publisher has no active demand");
                }
            }
            return 0;
        }
        throw std::runtime_error("unknown catalog operation");
    }

    Result<void> on_stop() override {
        publishers_.clear();
        return {};
    }
};
}
REGISTER_MODULE(CatalogPublisher, "catalogPublisher")
