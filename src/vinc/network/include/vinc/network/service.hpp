#pragma once
#include <vinc/network/error.hpp>
#include <memory>
#include <string_view>
#include <string>
#include <vector>

namespace vinc::message_bus {
class Client;
}
namespace vinc::network {
// Owned by the official Host. All methods and destruction run on the Manual
// pump thread. No Socket or control session is created by a user Module.
class Service {
public:
    Service();
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    using MessageName = std::string_view (*)(std::uint64_t);
    Result<void> start(message_bus::Client&, const std::vector<std::string>& args, MessageName);
    Result<void> poll();
    Result<std::string> command(const std::vector<std::string>& args);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
