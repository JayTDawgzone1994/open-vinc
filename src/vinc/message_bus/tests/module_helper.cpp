// Message Bus fault-injection module used only by tests. Private ring buffer access deliberately
// holds a reader lease so confirmed process death can exercise BusManager reclamation.

#include <vinc/module/base_module.hpp>
#include <vinc_messages/Frame.hpp>
#include <vinc_messages/Point.hpp>
#include <atomic>
#include <cstdlib>
#include <optional>
#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <vinc/message_bus/detail/runtime.hpp>

namespace {
constexpr int helper_error_base = -100;
constexpr unsigned payload_pattern_modulus = 251;
constexpr std::size_t default_payload_bytes = 16;
}

class MessageBusTestModule : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
    std::optional<vinc::message_bus::Publisher<vinc::Frame>> publisher_;
    std::optional<vinc::message_bus::Subscriber<vinc::Frame>> subscriber_;
    std::vector<vinc::message_bus::Subscriber<vinc::Frame>> held_subscriptions_;
    std::vector<vinc::message_bus::Publisher<vinc::Frame>> held_publishers_;
    std::optional<vinc::message_bus::WriteLoan<vinc::Frame>> loan_;
    std::unique_ptr<vinc::Frame> copied_;
    std::string topic_;
    std::shared_ptr<vinc::message_bus::detail::RingBuffer> held_ring_buffer_;
    std::uint32_t held_reader_ = 0;
    std::atomic<std::int32_t> callback_sequence_{0};

    // Called only at quiescent points so the independent reads are comparable.
    vinc::Result<int32_t> summary_publishers() {
        constexpr auto budget = std::chrono::seconds{5};
        const auto deadline = std::chrono::steady_clock::now() + budget;
        auto page = context.query_topic_diagnostics({topic_, vinc::Frame::schema().hash, {}}, deadline);
        if (!page) {
            return std::unexpected(page.error());
        }

        auto exact = context.inspect_topic(topic_, deadline);
        if (!exact) {
            return std::unexpected(exact.error());
        }

        if (!*exact) {
            return -11;
        }
        if (page->topics.size() != 1 || !page->next.empty()) {
            return -12;
        }

        const auto& summary = page->topics.front();
        const auto& detail = **exact;
        if (summary.name != topic_ || summary.schema != detail.schema ||
            summary.subscribers != detail.subscribers || summary.lost_messages != detail.lost_messages ||
            summary.oversized_messages != detail.oversized_messages ||
            summary.publishers.size() != detail.publishers.size()) {
            return -13;
        }

        for (std::size_t index = 0; index < summary.publishers.size(); ++index) {
            const auto& publisher = summary.publishers[index];
            const auto& full = detail.publishers[index];
            if (publisher.id != full.id || publisher.published != full.stats.published ||
                publisher.collisions != full.stats.collisions || publisher.current_wait_ns != full.stats.current_wait_ns) {
                return -14;
            }
        }

        return static_cast<int32_t>(summary.publishers.size());
    }

    vinc::Result<std::unique_ptr<vinc::Frame>> next_for_test() {
        auto core = vinc::message_bus::detail::DispatchAccess::core(*subscriber_);
        auto boundary = vinc::message_bus::detail::capture(core);
        if (!boundary) {
            return std::unexpected(boundary.error());
        }
        auto result = vinc::message_bus::detail::read_batch(core, *boundary, vinc::Frame::schema(),
            [](vinc::message::detail::Binding binding) -> std::unique_ptr<vinc::BaseMessage> {
                return std::unique_ptr<vinc::Frame>(new vinc::Frame(
                    vinc::message::detail::RecordAccess::bind<vinc::Frame>(std::move(binding))));
            });
        if (!result) {
            return std::unexpected(result.error());
        }
        return std::unique_ptr<vinc::Frame>(static_cast<vinc::Frame*>(result->release()));
    }

    static int failure(const vinc::Error& failure) {
        if (failure.domain == vinc::ErrorDomain::ModuleSystem && !failure.causes().empty()) {
            const auto& cause = failure.causes().front();
            if (cause.domain == vinc::ErrorDomain::MessageBus) {
                return helper_error_base - cause.code;
            }
        }
        return helper_error_base - static_cast<int>(failure.code);
    }

    static vinc::Result<void> fill(vinc::Frame& frame, std::uint64_t value, std::size_t bytes) {
        frame.data().sequence = value;
        auto payload = frame.data().payload.copy_from(
            std::vector<std::uint8_t>(bytes, static_cast<std::uint8_t>(value % payload_pattern_modulus)));
        if (!payload) {
            return payload;
        }
        auto resized = frame.data().detections.resize(1);
        if (!resized) {
            return resized;
        }
        frame.data().detections[0].data().id = static_cast<std::uint32_t>(value);
        return frame.data().detections[0].data().label.assign("nested detection");
    }

public:
    MessageBusTestModule()
        : BaseModule("busNode", {.topic_workers = std::getenv("VINC_TEST_PARALLEL_RECOVERY") ? 2u : 0u}) {
    }

    vinc::Result<std::string> on_name(std::vector<std::string>& args) override {
        if (args.size() >= 2 && args[0] == "--name") {
            auto name = args[1];
            args.erase(args.begin(), args.begin() + 2);
            return name;
        }

        return get_module_name();
    }

    vinc::Result<void> on_start(const std::vector<std::string>& args) override {
        if (args.size() < 2) {
            return std::unexpected(vinc::Error{vinc::module_system::ErrorCode::InvalidArgument,
                                               vinc::module_system::ErrorOperation::StartHook});
        }
        topic_ = args[1];
        if (args[0] == "pub" || args[0] == "lazy-pub") {
            vinc::message_bus::PublisherOptions options;
            if (args[0] == "lazy-pub") {
                options.allocation = vinc::message_bus::Allocation::Lazy;
            }

            if (args.size() > 2) {
                options.slots = static_cast<std::uint32_t>(std::stoul(args[2]));
            }

            if (args.size() > 3) {
                options.max_message_bytes = std::stoull(args[3]);
            }

            auto result = context.advertise<vinc::Frame>(topic_, options);
            if (!result) {
                return std::unexpected(result.error());
            }

            publisher_.emplace(std::move(*result));
        } else {
            vinc::message_bus::SubscriberOptions options;
            if (args.size() > 2 && args[2] == "new") {
                options.start = vinc::message_bus::StartPosition::NewOnly;
            }

            auto result = context.subscribe<vinc::Frame>(topic_, options);
            if (!result) {
                return std::unexpected(result.error());
            }

            subscriber_.emplace(std::move(*result));
        }

        return {};
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (args.empty()) {
            return 0;
        }

        const auto& command = args[0];
        if (command == "track-callback") {
            auto endpoint = context.subscribe<vinc::Frame>(topic_, [this](auto message) {
                callback_sequence_.store(static_cast<std::int32_t>(message->data().sequence.get()));
            });
            if (!endpoint) {
                return std::unexpected(endpoint.error());
            }

            held_subscriptions_.push_back(std::move(*endpoint));
            return 0;
        }
        if (command == "callback-sequence") {
            return callback_sequence_.load();
        }

        if (command == "subscriber-count" && publisher_) {
            return static_cast<std::int32_t>(publisher_->subscriber_count());
        }

        if (command == "subscriptions-of" && args.size() == 3) {
            auto subscribers = context.subscribers_info(topic_);
            if (!subscribers) {
                return std::unexpected(subscribers.error());
            }

            const auto mid = std::stoull(args[2]);
            std::uint64_t previous = 0;
            for (const auto& subscriber : *subscribers) {
                if (subscriber.mid != mid || subscriber.module_name != args[1] ||
                    subscriber.subscription_id <= previous) {
                    return -1;
                }
                previous = subscriber.subscription_id;
            }

            return static_cast<std::int32_t>(subscribers->size());
        }

        if (command == "hold-subscription" && args.size() == 2) {
            auto subscriber = context.subscribe<vinc::Frame>(args[1]);
            if (!subscriber) {
                return std::unexpected(subscriber.error());
            }

            held_subscriptions_.push_back(std::move(*subscriber));
            return 0;
        }

        if (command == "hold-callback" && args.size() == 2) {
            auto endpoint = context.subscribe<vinc::Frame>(args[1], [](std::unique_ptr<vinc::Frame>) {});
            if (!endpoint) {
                return std::unexpected(endpoint.error());
            }

            held_subscriptions_.push_back(std::move(*endpoint));
            return 0;
        }

        if (command == "hold-publisher" && args.size() == 2) {
            auto endpoint = context.advertise<vinc::Frame>(args[1], {.slots = 2, .max_message_bytes = 4096});
            if (!endpoint) {
                return std::unexpected(endpoint.error());
            }

            held_publishers_.push_back(std::move(*endpoint));
            return 0;
        }

        if (command == "clear-publishers") {
            held_publishers_.clear();
            auto barrier = context.list_topics();
            if (!barrier) {
                return std::unexpected(barrier.error());
            }

            return 0;
        }

        if (command == "clear-and-subscribe" && args.size() == 2) {
            held_subscriptions_.clear();
            auto replacement = context.subscribe<vinc::Frame>(args[1]);
            if (!replacement) {
                return std::unexpected(replacement.error());
            }

            auto closed = replacement->close();
            if (!closed) {
                return std::unexpected(closed.error());
            }

            return 0;
        }

        if (command == "release-subscription" && !held_subscriptions_.empty()) {
            held_subscriptions_.pop_back();
            // Order the following admission check after the last endpoint's release.
            auto barrier = context.list_topics();
            if (!barrier) {
                return std::unexpected(barrier.error());
            }

            return 0;
        }

        if (command == "probe-explicit-publisher" && args.size() == 2) {
            auto publisher = context.advertise<vinc::Frame>(args[1], {.slots = 2, .max_message_bytes = 4096});
            if (!publisher) {
                return std::unexpected(publisher.error());
            }

            return 0;
        }
        if (command == "probe-subscription" && args.size() == 2) {
            auto subscriber = context.subscribe<vinc::Frame>(args[1]);
            if (!subscriber) {
                return std::unexpected(subscriber.error());
            }

            auto closed = subscriber->close();
            if (!closed) {
                return std::unexpected(closed.error());
            }

            return 0;
        }

        if (command == "crash") {
            std::_Exit(42);
        }

        if (command == "pin") {
            auto attachments = vinc::message_bus::detail::inspect_sources(vinc::message_bus::detail::DispatchAccess::core(*subscriber_));
            if (attachments.size() != 1) {
                return -10;
            }

            auto& attachment = attachments[0];
            auto ring_buffer = vinc::message_bus::detail::RingBuffer::open(attachment.descriptor, false);
            if (!ring_buffer) {
                return failure(ring_buffer.error());
            }

            auto candidate = (*ring_buffer)->candidate(0, true);
            if (!candidate || !(*ring_buffer)->protect(*candidate, attachment.reader)) {
                return -11;
            }
            held_ring_buffer_ = std::move(*ring_buffer);
            held_reader_ = attachment.reader;
            return 0; // Test-only pause at the protected copy boundary.
        }

        if (command == "unpin") {
            if (held_ring_buffer_) {
                held_ring_buffer_->unprotect(held_reader_);
            }

            held_ring_buffer_.reset();
            return 0;
        }

        if (command == "wrong-schema") {
            auto result = context.advertise<vinc::Point>(topic_);
            return result ? 999 : failure(result.error());
        }

        if (command == "next" || command == "last") {
            auto result = command == "next" ? next_for_test() : subscriber_->get_last();
            if (!result) {
                return failure(result.error());
            }
            copied_ = std::move(*result);
            if (copied_->topic_name() != topic_ || copied_->publisher_name() == "unknown" ||
                copied_->get_message_timestamp() < 1'000'000'000'000'000'000ULL ||
                !copied_->get_message_monotonic_timestamp() || !copied_->get_topic_count() ||
                !copied_->publisher_instance()) {
                return -999;
            }

            const auto value = copied_->data().sequence.get();
            if (copied_->data().detections[0].data().id.get() != value ||
                copied_->data().detections[0].data().label.str() != "nested detection") {
                return -998;
            }

            for (const auto byte : std::as_const(copied_->data().payload)) {
                if (byte != value % payload_pattern_modulus) {
                    return -997;
                }
            }

            return static_cast<int32_t>(value);
        }

        if (command == "copy-value") {
            return copied_ ? static_cast<int32_t>(copied_->data().sequence.get()) : -1;
        }

        if (command == "publisher-is" && args.size() == 2) {
            return copied_ && copied_->publisher_name() == args[1] ? 1 : 0;
        }

        if (command == "copy-size") {
            return copied_ ? static_cast<int32_t>(copied_->data().payload.size()) : -1;
        }

        if (command == "count") {
            return copied_ ? static_cast<int32_t>(copied_->get_topic_count()) : -1;
        }

        if (command == "slots") {
            return static_cast<int32_t>(publisher_->stats().effective_slots);
        }

        if (command == "bytes") {
            return static_cast<int32_t>(publisher_->stats().max_message_bytes);
        }

        if (command == "requested-slots") {
            return static_cast<int32_t>(publisher_->stats().requested_slots);
        }

        if (command == "compact-bytes") {
            auto message = vinc::make_message<vinc::Frame>();
            auto filled = fill(*message, 42, default_payload_bytes);
            if (!filled) {
                return std::unexpected(filled.error());
            }

            auto usage = message->usage();
            if (!usage) {
                return std::unexpected(usage.error());
            }

            return static_cast<int32_t>(usage->compact_bytes);
        }

        if (command == "default-slots") {
            auto entry = context.param.read_current("vinc.pub_default_slots");
            if (!entry) {
                return std::unexpected(entry.error());
            }

            auto value = entry->get<std::uint32_t>();
            if (!value) {
                return std::unexpected(value.error());
            }

            return static_cast<int32_t>(*value);
        }

        if (command == "write-default") {
            auto result = context.param.set<std::uint32_t>("vinc.pub_default_slots", 17);
            if (result) {
                return 99;
            }

            const auto causes = result.error().causes();
            const bool denied = result.error().is(vinc::param::ErrorCode::PermissionDenied) ||
                (!causes.empty() && causes.back().domain == vinc::ErrorDomain::Param &&
                 causes.back().code == static_cast<std::int32_t>(vinc::param::ErrorCode::PermissionDenied));
            return denied ? 0 : -1;
        }

        if (command == "published") {
            return static_cast<int32_t>(publisher_->stats().published);
        }

        if (command == "collisions") {
            return static_cast<int32_t>(publisher_->stats().collisions);
        }

        if (command == "waited") {
            return publisher_->stats().total_wait_ns > 0 && publisher_->stats().longest_wait_ns > 0 ? 1 : 0;
        }

        if (command == "drop") {
            loan_.reset();
            return 0;
        }

        if (command == "commit") {
            if (!loan_) {
                return -1;
            }

            auto result = publisher_->commit(*loan_);
            if (!result) {
                return failure(result.error());
            }

            loan_.reset();
            return 0;
        }

        if (command == "close") {
            publisher_.reset();
            return 0;
        }

        if (command == "summary-publishers") {
            return summary_publishers();
        }

        if (command == "subscribers") {
            auto page = context.inspect_topics();
            if (!page) {
                return failure(page.error());
            }
            for (const auto& topic : page->topics) {
                if (topic.name == topic_) {
                    return static_cast<std::int32_t>(topic.subscribers);
                }
            }
            return 0;
        }

        if (command == "burst" && args.size() == 3) {
            constexpr std::uint64_t maximum_burst_records = 4096;
            const auto count = std::stoull(args[1]);
            const auto bytes = std::stoull(args[2]);
            if (count > maximum_burst_records) {
                return -2;
            }
            auto message = vinc::make_message<vinc::Frame>();
            for (std::uint64_t sequence = 1; sequence <= count; ++sequence) {
                auto filled = fill(*message, sequence, static_cast<std::size_t>(bytes));
                if (!filled) {
                    return failure(filled.error());
                }
                auto published = publisher_->push(*message);
                if (!published) {
                    return failure(published.error());
                }
            }
            return 0;
        }

        if (command == "push" || command == "loan") {
            const auto value = std::stoull(args.at(1));
            const auto bytes = args.size() > 2 ? std::stoull(args[2]) : default_payload_bytes;
            if (command == "loan") {
                auto result = publisher_->get_next();
                if (!result) {
                    return failure(result.error());
                }

                if (!result->available()) {
                    return 1;
                }

                loan_.emplace(std::move(*result));
                auto filled = fill(**loan_, value, static_cast<std::size_t>(bytes));
                if (!filled) {
                    return std::unexpected(vinc::wrap_error(vinc::module_system::ErrorCode::HookFailed,
                                                            vinc::module_system::ErrorOperation::CommandHook,
                                                            filled.error()));
                }
                return 0;
            }

            auto message = vinc::make_message<vinc::Frame>();
            auto filled = fill(*message, value, static_cast<std::size_t>(bytes));
            if (!filled) {
                return std::unexpected(vinc::wrap_error(vinc::module_system::ErrorCode::HookFailed,
                                                        vinc::module_system::ErrorOperation::CommandHook,
                                                        filled.error()));
            }
            auto result = publisher_->push(*message);
            if (message->data().sequence.get() != value || message->data().payload.size() != bytes) {
                return -996;
            }

            if (!result) {
                return failure(result.error());
            }

            switch (*result) {
                case vinc::message_bus::PublishStatus::Published:
                    return 0;
                case vinc::message_bus::PublishStatus::NoSubscribers:
                    return 1;
                case vinc::message_bus::PublishStatus::NotReady:
                    return 2;
            }
        }

        return -2;
    }
};
REGISTER_MODULE(MessageBusTestModule, "messageBusTest")
