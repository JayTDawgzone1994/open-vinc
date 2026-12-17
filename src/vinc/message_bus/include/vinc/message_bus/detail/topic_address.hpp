#pragma once

#include <vinc/detail/instance_name.hpp>

namespace vinc::message_bus::detail {
inline constexpr std::size_t maximum_name_bytes = 256;
// Address delimiters and the remote instance never consume the local Topic budget.
inline constexpr auto maximum_address_bytes = maximum_name_bytes + vinc::detail::maximum_instance_name_bytes + 2;

// Topic separators describe user naming, never Module ownership. Keep this
// check separate from existing length/encoding validation and its diagnostics.
inline bool valid_topic_separators(std::string_view topic) noexcept {
    return topic.find('.') == std::string_view::npos;
}

inline std::string_view remote_instance(std::string_view address) noexcept {
    const auto separator = address.find('/');
    if (!address.starts_with('@') || separator == address.npos || separator <= 1) {
        return {};
    }
    return address.substr(1, separator - 1);
}

inline bool valid_address(std::string_view name) noexcept {
    if (name.starts_with('@')) {
        const auto instance = remote_instance(name);
        if (!vinc::detail::valid_instance_name(instance)) {
            return false;
        }

        name.remove_prefix(instance.size() + 2);
    }
    return !name.empty() && !name.starts_with('@') && name.size() <= maximum_name_bytes &&
           name.find('\0') == name.npos && valid_topic_separators(name);
}

inline bool within_address_budget(std::string_view key) noexcept {
    // Search terms and exclusive cursors can be partial names.
    return key.size() <= (key.starts_with('@') ? maximum_address_bytes : maximum_name_bytes);
}
}
