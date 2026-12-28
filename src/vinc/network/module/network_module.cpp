#include <vinc/module/base_module.hpp>
#include <vinc/module/detail/context_image_access.hpp>
#include <vinc/network/service.hpp>
#include <vinc_messages/message_names.hpp>
#include <iostream>

namespace {
using namespace vinc;

class NetworkModule final : public BaseModule<RunMode::Manual> {
    std::optional<network::Service> service_;

public:
    NetworkModule() : BaseModule("network") {}

    Result<void> on_start(const std::vector<std::string>& args) override {
        auto client = detail::ContextImageAccess::client(context);
        if (!client) {
            return std::unexpected(wrap_error(network::ErrorCode::BusFailed,
                network::ErrorOperation::Start, client.error()));
        }

        service_.emplace();
        return service_->start(client->get(), args, message::name_for_hash);
    }

    Result<void> main() override {
        while (context.living()) {
            auto pumped = context.pumpOnce();
            if (!pumped) {
                return std::unexpected(pumped.error());
            }
            if (pumped->stopped) {
                break;
            }

            auto work = service_->poll();
            if (!work) {
                return work;
            }
        }
        return {};
    }

    Result<void> on_stop() override {
        service_.reset();
        return {};
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (!args.empty() && args.front() == get_module_name()) {
            args.erase(args.begin());
        }

        auto result = service_->command(args);
        if (!result) {
            return std::unexpected(result.error());
        }

        std::cout << *result << std::endl;
        return 0;
    }
};
}
REGISTER_MODULE(NetworkModule, "vincNetwork")
