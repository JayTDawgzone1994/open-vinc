// Small production-message publisher for real UI/ModuleHost integration tests.
#include <vinc/module/base_module.hpp>
#include <vinc_messages/UserExampleFrame.hpp>
#include <optional>

class TopicSource final : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
    using Publisher = vinc::message_bus::Publisher<vinc::UserExampleFrame>;
    std::optional<Publisher> publisher_;
    std::optional<Publisher> lazy_;
    std::optional<Publisher> dedicated_;

public:
    TopicSource() : BaseModule("previewSource") {
    }

    vinc::Result<void> on_start(const std::vector<std::string>&) override {
        auto publisher = context.advertise<vinc::UserExampleFrame>("ui/preview", {.slots = 4, .max_message_bytes = 4096});
        if (!publisher) {
            return std::unexpected(publisher.error());
        }

        publisher_.emplace(std::move(*publisher));
        auto lazy = context.advertise<vinc::UserExampleFrame>("ui/lazy", {
            .slots = 2, .max_message_bytes = 4096, .allocation = vinc::message_bus::Allocation::Lazy});
        if (!lazy) {
            return std::unexpected(lazy.error());
        }

        lazy_.emplace(std::move(*lazy));
        auto dedicated = context.advertise<vinc::UserExampleFrame>("!ui/private/image", {
            .slots = 2, .max_message_bytes = 4096, .allocation = vinc::message_bus::Allocation::Lazy});
        if (!dedicated) {
            return std::unexpected(dedicated.error());
        }

        dedicated_.emplace(std::move(*dedicated));
        return {};
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        auto message = vinc::make_message<vinc::UserExampleFrame>();
        message->data().sequence = 42;
        auto note = message->data().note.assign("<script>plain text</script>");
        if (!note) {
            return std::unexpected(note.error());
        }

        auto& target = !args.empty() && args.back() == "lazy" ? lazy_ : publisher_;
        auto published = target->push(*message);
        if (!published) {
            return std::unexpected(published.error());
        }

        if (*published == vinc::message_bus::PublishStatus::Published) {
            return 0;
        }

        return 1;
    }
};
REGISTER_MODULE(TopicSource, "uiTopicSource")
