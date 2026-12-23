#pragma once
#include <vinc/network/error.hpp>
#include <vinc/error_catalog.hpp>
#include <array>

namespace vinc::network::detail {
inline constexpr std::array error_entries{
    ErrorCodeEntry{ErrorCode::InvalidArgument, "Invalid argument"},
    ErrorCodeEntry{ErrorCode::TransportFailed, "Transport failed"},
    ErrorCodeEntry{ErrorCode::BusFailed, "Bus operation failed"},
    ErrorCodeEntry{ErrorCode::Protocol, "Invalid network frame"},
    ErrorCodeEntry{ErrorCode::CapacityExceeded, "Network capacity exceeded"},
    ErrorCodeEntry{ErrorCode::ResourceExhausted, "Network resources exhausted"},
    ErrorCodeEntry{ErrorCode::Unavailable, "Peer unavailable"}
};
inline constexpr std::array operation_entries{
    ErrorOperationEntry{ErrorOperation::Start, "Start"},
    ErrorOperationEntry{ErrorOperation::Poll, "Poll"},
    ErrorOperationEntry{ErrorOperation::Command, "Command"},
    ErrorOperationEntry{ErrorOperation::Import, "Import"},
    ErrorOperationEntry{ErrorOperation::Export, "Export"},
    ErrorOperationEntry{ErrorOperation::Connect, "Connect"},
    ErrorOperationEntry{ErrorOperation::Exchange, "Exchange"}
};
inline constexpr ErrorCatalog error_catalog{ErrorDomain::Network, "Network", error_entries, operation_entries};
static_assert(valid_catalog(error_catalog));
}
