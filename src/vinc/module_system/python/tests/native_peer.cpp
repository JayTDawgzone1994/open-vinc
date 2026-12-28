#include <vinc/module/base_module.hpp>
#include <vinc_messages/int3.hpp>
#include <chrono>
#include <optional>
#include <limits>

namespace {
using namespace vinc;
class NativePeer : public BaseModule<RunMode::FrameworkLoop> {
    std::optional<message_bus::Publisher<int3>> padding_publisher_;
    std::optional<message_bus::Publisher<int3>> publisher_;
    std::optional<message_bus::Subscriber<int3>> subscriber_;
    std::optional<message_bus::Publisher<int3>> dedicated_reply_;
    std::optional<message_bus::LoanedSubscriber<int3>> dedicated_request_;

    Result<void> start_dedicated_echo() {
        // Exercise the same relative spelling in opposite directions across
        // two processes. Never wait for another Reader while holding a loan.
        constexpr auto address = "!pythonNode/python/echo";
        auto reply = context.advertise<int3>(address, {.reader_wait_timeout = std::chrono::milliseconds::zero()});
        if (!reply) {
            return std::unexpected(reply.error());
        }

        dedicated_reply_.emplace(std::move(*reply));
        auto request = context.subscribe_loaned<int3>(address, [this](const message_bus::ReadLoan<int3>& loan) {
            if (loan.publisher_name() != "pythonNode" || loan.topic_name() != "!pythonNode/python/echo") {
                contract_violation("Unexpected dedicated Python request identity");
            }

            auto slot = dedicated_reply_->get_next();
            if (!slot || !slot->available()) {
                contract_violation("Expected an available dedicated reply slot");
            }

            (*slot)->data().x = loan.data().x.get() + 1;
            if (!dedicated_reply_->commit(*slot)) {
                contract_violation("Failed to commit dedicated Python reply");
            }
        });
        if (!request) {
            return std::unexpected(request.error());
        }

        dedicated_request_.emplace(std::move(*request));
        return {};
    }

public:
    NativePeer() : BaseModule("nativeNode") {
    }
    Result<void> on_start(const std::vector<std::string>& args) override {
        auto limited = context.param.register_param<std::int32_t>("fixed", 7,
            {.restart_hint = param::RestartHint::Module});
        if (!limited) {
            return limited;
        }

        auto shared = context.param.register_param<std::int32_t>("shared", 7, {.permission = param::Permission::Public});
        if (!shared) {
            return shared;
        }

        // Consume one Bus ID without allocating another MID. The reply Publisher
        // can then share its numeric ID with the receiving Python Module.
        if (!args.empty() && args.front() == "same-id") {
            auto padding = context.advertise<int3>("python/padding");
            if (!padding) {
                return std::unexpected(padding.error());
            }

            padding_publisher_.emplace(std::move(*padding));
        }

        auto publisher = context.advertise<int3>("python/reply");
        if (!publisher) {
            return std::unexpected(publisher.error());
        }

        publisher_.emplace(std::move(*publisher));
        auto subscriber = context.subscribe<int3>("python/request", [this](std::unique_ptr<int3> message) {
            if (message->publisher_name() != "pythonNode" || message->data().x.get() != 42 ||
                message->topic_name() != "python/request") {
                contract_violation("Python/native fixture received unexpected data or identity");
            }

            message->data().y = 84;
            auto sent = publisher_->push(*message);
            if (!sent) {
                contract_violation("Python/native fixture failed to echo");
            }
        });
        if (!subscriber) {
            return std::unexpected(subscriber.error());
        }

        subscriber_.emplace(std::move(*subscriber));
        if (!args.empty() && (args.front() == "normal" || args.front() == "loan-error")) {
            return start_dedicated_echo();
        }

        return {};
    }
    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        // Test-only query: obtain the expected identity independently of received
        // message metadata. This fixture uses only a few IDs, fitting the hook result.
        if (!args.empty() && args.front() == "publisher-id") {
            std::string cursor;
            do {
                auto diagnostics = context.inspect_topics(cursor);
                if (!diagnostics) {
                    return std::unexpected(diagnostics.error());
                }

                for (const auto& topic : diagnostics->topics) {
                    if (topic.name != "python/reply") {
                        continue;
                    }

                    for (const auto& publisher : topic.publishers) {
                        if (publisher.owner == get_mid() && publisher.name == "nativeNode") {
                            if (publisher.id == 0 || publisher.id > (std::numeric_limits<std::int32_t>::max)()) {
                                contract_violation("Fixture Publisher ID does not fit the test hook result");
                            }

                            return static_cast<std::int32_t>(publisher.id);
                        }
                    }
                }

                cursor = diagnostics->next;
            } while (!cursor.empty());

            contract_violation("Fixture reply Publisher missing from Bus diagnostics");
        }

        return 0;
    }
};
}
REGISTER_MODULE(NativePeer, "nativePeer")
