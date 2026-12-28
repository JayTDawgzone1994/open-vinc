#include <vinc/control_api/service.hpp>
#include <vinc/module/base_module.hpp>

namespace {
using namespace vinc;

class ControlModule final : public BaseModule<RunMode::Manual> {
    control_api::Service service_;

public:
    ControlModule() : BaseModule("control") {}

    Result<void> on_start(const std::vector<std::string>&) override {
        return service_.start(context);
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

            auto work = service_.poll();
            if (!work) {
                return work;
            }
        }

        return {};
    }

    Result<void> on_stop() override {
        return service_.stop();
    }

    Result<CommandReply> module_interface(std::vector<std::string>) override {
        // Never expose a second path to management operations via the Shell.
        return 1;
    }
};
}
REGISTER_MODULE(ControlModule, "vincControl")
