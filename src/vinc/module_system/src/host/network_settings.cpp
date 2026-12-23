#include <vinc/module/detail/network_settings.hpp>

#include <vinc/config.hpp>
#include <vinc/detail/instance_name.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/module/error.hpp>
#include <vinc/osal/random.hpp>
#include <vinc/osal/socket_address.hpp>
#include <charconv>
#include <map>
#include <span>

namespace vinc::detail {
namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;

bool valid_interface(std::string_view text) {
    if (text.empty()) {
        return true;
    }

    const auto address = osal::IPv4Address::parse(text);
    // An empty setting explicitly selects the OS default. A supplied value
    // must identify a unicast interface, never a wildcard or a group.
    return address && address->bytes.front() != 0 && address->bytes.front() < 224;
}

// Only central parses the persisted list. Pass validated fields as separate
// bootstrap arguments so a restart never consults pending Param edits.
using PeerAddresses = std::map<std::string, std::pair<std::string, std::uint16_t>>;
std::optional<PeerAddresses> parse_peers(std::string_view text) {
    PeerAddresses peers;
    while (!text.empty()) {
        const auto comma = text.find(',');
        auto endpoint = text.substr(0, comma);
        const auto equals = endpoint.find('=');
        const auto separator = endpoint.find(':');
        if (equals == endpoint.npos || separator == endpoint.npos || separator <= equals) {
            return {};
        }

        const auto name = endpoint.substr(0, equals);
        const auto ip = endpoint.substr(equals + 1, separator - equals - 1);
        const auto value = endpoint.substr(separator + 1);
        std::uint16_t port = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, port);
        if (!valid_instance_name(name) || ip.empty() || !valid_interface(ip) ||
            parsed.ec != std::errc{} || parsed.ptr != end || !port) {
            return {};
        }

        if (!peers.try_emplace(std::string(name), std::string(ip), port).second) {
            return {};
        }
        if (comma == text.npos) {
            break;
        }

        text.remove_prefix(comma + 1);
        if (text.empty()) {
            return {};
        }
    }
    return peers;
}

Result<std::uint64_t> new_vid() {
    std::uint64_t vid = 0;
    auto generated = osal::random_bytes(std::as_writable_bytes(std::span{&vid, 1}));
    if (!generated) {
        return std::unexpected(wrap_error(ErrorCode::ResourcesUnavailable, ErrorOperation::Start,
                                          generated.error()));
    }

    if (!vid) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::Start});
    }
    return vid;
}

Result<void> register_settings(ModuleManager& manager, const std::string& instance) {
    const auto add = [&](const char* name, param::Value value) {
        return ManagerAccess::register_param(manager, name, std::move(value), param::RestartHint::App);
    };
    auto enabled = add("network_enabled", config::network_enabled);
    if (!enabled) {
        return enabled;
    }

    auto name = add("network_name", instance);
    if (!name) {
        return name;
    }

    auto port = add("network_port", config::network_port);
    if (!port) {
        return port;
    }

    auto local = add("network_interface", std::string{});
    if (!local) {
        return local;
    }

    return add("network_peers", std::string{});
}

Error invalid_setting(param::ErrorOperation operation) {
    return wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam,
                      Error{param::ErrorCode::InvalidValue, operation});
}
}

Result<void> validate_network_edit(std::string_view name, std::string_view value) {
    if (name == "vinc.network_port") {
        const auto parsed = param::parse_value(param::Type::UInt16, value);
        if (!parsed || !std::get<std::uint16_t>(*parsed)) {
            return std::unexpected(invalid_setting(param::ErrorOperation::Set));
        }
    } else if ((name == "vinc.network_name" && !valid_instance_name(value)) ||
               (name == "vinc.network_interface" && !valid_interface(value)) ||
               (name == "vinc.network_peers" && !parse_peers(value))) {
        return std::unexpected(invalid_setting(param::ErrorOperation::Set));
    }

    return {};
}

Result<std::vector<std::string>> prepare_network(ModuleManager& manager, const std::string& instance,
                                                message_bus::detail::BusManager& bus) {
    auto registered = register_settings(manager, instance);
    if (!registered) {
        return std::unexpected(registered.error());
    }

    auto values = ManagerAccess::read_params(manager, {
        "vinc.network_enabled", "vinc.network_name", "vinc.network_port", "vinc.network_interface",
        "vinc.network_peers"});
    if (!values) {
        return std::unexpected(values.error());
    }

    const auto enabled = values->at("vinc.network_enabled").get<bool>();
    const auto name = values->at("vinc.network_name").get<std::string>();
    const auto port = values->at("vinc.network_port").get<std::uint16_t>();
    const auto interface_ip = values->at("vinc.network_interface").get<std::string>();
    const auto endpoints = values->at("vinc.network_peers").get<std::string>();
    if (!enabled || !name || !port || !interface_ip || !endpoints) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam,
            Error{param::ErrorCode::TypeMismatch, param::ErrorOperation::ReadCurrent}));
    }

    // Invalid saved settings must not silently fall back to a wider listener,
    // another local identity or another port. Local services remain available.
    const auto peers = parse_peers(*endpoints);
    if (!valid_instance_name(*name) || !*port || !valid_interface(*interface_ip) ||
        !peers || peers->contains(*name)) {
        return std::unexpected(invalid_setting(param::ErrorOperation::ReadCurrent));
    }

    if (!*enabled) {
        return std::vector<std::string>{};
    }

    auto vid = new_vid();
    if (!vid) {
        return std::unexpected(vid.error());
    }

    std::vector<std::string> arguments{
        "--name", *name, "--vid", std::to_string(*vid), "--port", std::to_string(*port)};
    if (!interface_ip->empty()) {
        arguments.emplace_back("--interface");
        arguments.push_back(*interface_ip);
    }

    for (const auto& [peer, address] : *peers) {
        arguments.emplace_back("--peer");
        arguments.push_back(peer);
        arguments.push_back(address.first);
        arguments.push_back(std::to_string(address.second));
    }

    auto configured = bus.configure_network(*name);
    if (!configured) {
        return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::AccessMessageBus,
                                          configured.error()));
    }
    return arguments;
}
}
