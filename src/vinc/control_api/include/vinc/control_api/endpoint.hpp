#pragma once
#include <vinc/control_api/error.hpp>
#include <string_view>

namespace vinc::control_api {
// Central must own this App's instance lock and know that its old Control
// Host has exited. No probing, creation or cleanup of other Apps' endpoints.
Result<void> retire_endpoint(std::string_view app_name);
}
