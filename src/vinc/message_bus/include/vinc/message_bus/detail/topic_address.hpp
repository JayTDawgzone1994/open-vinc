#pragma once

#include <vinc/detail/instance_name.hpp>
#include <string>

namespace vinc::message_bus::detail {
inline constexpr std::size_t maximum_name_bytes = 256;
// Address delimiters and the remote instance never consume the local Topic budget.
inline constexpr auto maximum_address_bytes = maximum_name_bytes + vinc::detail::maximum_instance_name_bytes + 2;
inline constexpr std::size_t maximum_peer_name_bytes = 128;
inline constexpr auto maximum_dedicated_address_bytes = maximum_name_bytes + maximum_peer_name_bytes + 2;
inline constexpr auto maximum_dedicated_key_bytes = maximum_name_bytes + 2 * maximum_peer_name_bytes + 4;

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

inline bool valid_local_topic(std::string_view name) noexcept {
    return !name.empty() && !name.starts_with('@') && !name.starts_with('!') &&
           name.size() <= maximum_name_bytes && name.find('\0') == name.npos && valid_topic_separators(name);
}

// Ordinary registrations and remote addresses must never resolve to a private key.
inline bool valid_address(std::string_view name) noexcept {
    if (name.starts_with('@')) {
        const auto instance = remote_instance(name);
        if (!vinc::detail::valid_instance_name(instance)) {
            return false;
        }

        name.remove_prefix(instance.size() + 2);
    }
    return valid_local_topic(name);
}

inline bool valid_peer_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > maximum_peer_name_bytes) {
        return false;
    }

    for (const char ch : name) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
            return false;
        }
    }
    return true;
}

struct DedicatedAddress {
    std::string_view peer;
    std::string_view topic;

    bool valid() const noexcept {
        return valid_peer_name(peer) && valid_local_topic(topic);
    }
};

inline DedicatedAddress dedicated_address(std::string_view address) noexcept {
    const auto separator = address.find('/');
    if (!address.starts_with('!') || separator == address.npos) {
        return {};
    }
    return {address.substr(1, separator - 1), address.substr(separator + 1)};
}

inline bool valid_dedicated_address(std::string_view name) noexcept {
    return dedicated_address(name).valid();
}

// Only the registry builds this spelling. A registration always names one peer.
inline std::string dedicated_key(std::string_view publisher, std::string_view subscriber, std::string_view topic) {
    std::string key;
    key.reserve(publisher.size() + subscriber.size() + topic.size() + 4);
    key.append("!/").append(publisher).append("/").append(subscriber).append("/").append(topic);
    return key;
}

inline bool valid_dedicated_key(std::string_view name) noexcept {
    if (!name.starts_with("!/")) {
        return false;
    }
    name.remove_prefix(2);
    for (int index = 0; index < 2; ++index) {
        const auto separator = name.find('/');
        if (separator == name.npos || !valid_peer_name(name.substr(0, separator))) {
            return false;
        }
        name.remove_prefix(separator + 1);
    }
    return valid_local_topic(name);
}

inline bool valid_topic_key(std::string_view name) noexcept {
    return name.starts_with('!') ? valid_dedicated_key(name) : valid_address(name);
}

inline bool within_address_budget(std::string_view key) noexcept {
    // Search terms and exclusive cursors can be partial names.
    if (key.starts_with('!')) {
        return key.size() <= maximum_dedicated_key_bytes;
    }
    return key.size() <= (key.starts_with('@') ? maximum_address_bytes : maximum_name_bytes);
}
}
