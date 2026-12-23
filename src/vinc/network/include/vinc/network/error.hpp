#pragma once
#include <vinc/result.hpp>

namespace vinc::network {
enum class ErrorCode : std::int32_t {
    InvalidArgument = 1,
    TransportFailed = 2,
    BusFailed = 3,
    Protocol = 4,
    CapacityExceeded = 5,
    ResourceExhausted = 6,
    Unavailable = 7
};
enum class ErrorOperation : std::int32_t {
    Start = 1,
    Poll = 2,
    Command = 3,
    Import = 4,
    Export = 5,
    Connect = 6,
    Exchange = 7
};
}
namespace vinc {
template <> struct ErrorCodeTraits<network::ErrorCode> {
    static constexpr ErrorDomain domain = ErrorDomain::Network;
};
template <> struct ErrorOperationTraits<network::ErrorOperation> {
    static constexpr ErrorDomain domain = ErrorDomain::Network;
};
}
