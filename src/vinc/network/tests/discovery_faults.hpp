#pragma once

#include <vinc/osal/multicast_socket.hpp>
#include <system_error>

// Only the isolated discovery failure executable builds this variant of
// transport.cpp. Tests drive one Transport at a time on the owning thread.
namespace vinc::network::testing {
enum class Fault { None, Open, Registration, Send, ReceiveWouldBlock, Receive };
inline Fault pending = Fault::None;

inline bool consume(Fault stage) {
    if (pending != stage) {
        return false;
    }

    pending = Fault::None;
    return true;
}

// Model the error returned by OSAL without choosing a native multicast backend
// or relying on a particular interface being unavailable on the test host.
inline Result<osal::MulticastSocket> open(osal::IPv4Address group, std::uint16_t port,
                                          osal::MulticastOptions options) {
    if (consume(Fault::Open)) {
        const auto native = osal::native_error(std::make_error_code(std::errc::address_not_available));
        const Error cause{osal::ErrorCode::AddressNotAvailable, osal::ErrorOperation::SetSocketOption, native};
        return std::unexpected(wrap_error(osal::ErrorCode::AddressNotAvailable,
                                          osal::ErrorOperation::CreateSocket, cause));
    }

    return osal::MulticastSocket::open(group, port, options);
}

// Leave the real endpoint live. Transport must choose whether to retry or
// release it, including all native resources held by the current backend.
inline Result<std::size_t> send(osal::MulticastSocket& endpoint, std::span<const std::byte> bytes) {
    if (consume(Fault::Send)) {
        return std::unexpected(Error{osal::ErrorCode::Closed, osal::ErrorOperation::SendSocket});
    }

    return endpoint.try_send(bytes);
}

inline Result<osal::DatagramResult> receive_from(osal::MulticastSocket& endpoint, std::span<std::byte> bytes) {
    if (consume(Fault::ReceiveWouldBlock)) {
        return std::unexpected(Error{osal::ErrorCode::WouldBlock, osal::ErrorOperation::ReceiveSocket});
    }
    if (consume(Fault::Receive)) {
        return std::unexpected(Error{osal::ErrorCode::Closed, osal::ErrorOperation::ReceiveSocket});
    }

    return endpoint.try_receive_from(bytes);
}
}
