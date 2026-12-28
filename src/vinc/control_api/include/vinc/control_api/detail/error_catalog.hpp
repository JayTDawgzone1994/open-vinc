#pragma once
#include <vinc/control_api/error.hpp>
#include <vinc/error_catalog.hpp>
#include <array>

namespace vinc::control_api::detail {
inline constexpr std::array error_entries{
    ErrorCodeEntry{ErrorCode::InvalidIdentity, "Invalid application identity"},
    ErrorCodeEntry{ErrorCode::StorageFailed, "Local endpoint storage failed"},
    ErrorCodeEntry{ErrorCode::TransportFailed, "Local transport failed"},
    ErrorCodeEntry{ErrorCode::ResourceExhausted, "Control resources exhausted"},
    ErrorCodeEntry{ErrorCode::Protocol, "Invalid management response"},
    ErrorCodeEntry{ErrorCode::ManagementFailed, "Management service unavailable"}
};
inline constexpr std::array operation_entries{
    ErrorOperationEntry{ErrorOperation::Start, "Start"},
    ErrorOperationEntry{ErrorOperation::Poll, "Poll"},
    ErrorOperationEntry{ErrorOperation::Announce, "Announce"},
    ErrorOperationEntry{ErrorOperation::Retire, "Retire"}
};
inline constexpr ErrorCatalog error_catalog{ErrorDomain::ControlApi, "ControlApi", error_entries, operation_entries};
static_assert(valid_catalog(error_catalog));
}
