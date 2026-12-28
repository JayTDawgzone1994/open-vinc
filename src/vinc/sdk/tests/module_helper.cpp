// Compile an application module using only the aggregate public header.
#include <vinc/vinc.hpp>

class SdkModule final : public vinc::BaseModule<vinc::RunMode::FrameworkLoop> {
public:
    SdkModule() : BaseModule("sdkNode") {
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string>) override {
        return 17;
    }
};

REGISTER_MODULE(SdkModule, "sdkModule")
