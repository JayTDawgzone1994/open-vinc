#pragma once
#include <vinc/result.hpp>

namespace vinc::control_api {
enum class ErrorCode : std::int32_t {
    InvalidIdentity = 1,
    StorageFailed = 2,
    TransportFailed = 3,
    ResourceExhausted = 4,
    Protocol = 5,
    ManagementFailed = 6
};
enum class ErrorOperation : std::int32_t {
    Start = 1,
    Poll = 2,
    Announce = 3,
    Retire = 4
};
}
namespace vinc {
template <> struct ErrorCodeTraits<control_api::ErrorCode> {
    static constexpr ErrorDomain domain = ErrorDomain::ControlApi;
};
template <> struct ErrorOperationTraits<control_api::ErrorOperation> {
    static constexpr ErrorDomain domain = ErrorDomain::ControlApi;
};
}
