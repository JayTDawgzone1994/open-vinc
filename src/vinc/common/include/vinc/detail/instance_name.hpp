#pragma once

#include <cstddef>
#include <string_view>

namespace vinc::detail {
// Network and local names share spelling only. Changing the former must not
// change the local instance lock or journal identity selected by vinc_add_app.
inline constexpr std::size_t maximum_instance_name_bytes = 48;

constexpr bool valid_instance_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > maximum_instance_name_bytes) {
        return false;
    }

    for (const auto ch : name) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
            return false;
        }
    }
    return true;
}
}
