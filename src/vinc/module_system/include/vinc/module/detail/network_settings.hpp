#pragma once

#include <vinc/result.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace vinc {
class ModuleManager;
namespace message_bus::detail {
class BusManager;
}
namespace detail {
// Central owns the only writer for these Limited settings. Validate the
// requested edit before commit so an invalid interface cannot widen exposure.
Result<void> validate_network_edit(std::string_view name, std::string_view value);
Result<std::vector<std::string>> prepare_network(ModuleManager&, const std::string& instance,
                                                message_bus::detail::BusManager&);
}
}
