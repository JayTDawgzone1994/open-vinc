#pragma once

#include "transport_support.hpp"
#include <vinc/message_bus/detail/runtime.hpp>
#include <vinc/network/service.hpp>
#include <array>

namespace {
std::uint16_t available_port(std::uint16_t udp_source = 0) {
    // TCP and UDP have independent port spaces. Keep both possible numeric
    // collisions bound while asking for a distinct advertised TCP port.
    std::array<osal::Socket, 3> probes;
    for (auto& probe : probes) {
        probe = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "port probe");
        take(probe.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}), "bind port probe");
        const auto local = take(probe.local_address(), "assigned TCP port");
        const auto port = std::get<osal::IpEndpoint>(local).port;
        if (port != udp_source && port != vinc::config::network_discovery_port) {
            return port;
        }
    }

    throw std::runtime_error("could not allocate a distinct TCP port");
}

std::shared_ptr<vinc::message_bus::Client> service_client() {
    // Exercise the real Service without starting central. Fail demand scans immediately.
    namespace bus = vinc::message_bus;
    bus::detail::ControlTransport control;
    control.close = [] {};
    control.send = [](vinc::control::Frame) -> vinc::Result<void> {
        return std::unexpected(vinc::Error{bus::ErrorCode::Closed, bus::ErrorOperation::Submit});
    };
    return take(bus::detail::RuntimeAccess::create(std::move(control)), "test client");
}
}
