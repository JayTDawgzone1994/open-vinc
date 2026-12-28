#pragma once
#include <vinc/control_api/endpoint.hpp>
#include <vinc/osal/file_lock.hpp>
#include <filesystem>

namespace vinc::control_api::detail {
// The guard spans listener creation, publication, serving and retirement.
// A replacement or central recovery cannot race an old Host's destructor.
class EndpointLease {
public:
    EndpointLease() = default;
    EndpointLease(EndpointLease&&) noexcept = default;
    ~EndpointLease();
    Result<std::string> reserve(std::string_view app_name);
    Result<void> publish(std::string_view json);
    Result<void> retire();

private:
    std::filesystem::path directory_;
    std::string stem_;
    osal::FileLockGuard guard_;
};
}
