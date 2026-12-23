#include <vinc/osal/multicast_socket.hpp>
#include <vinc/osal/detail/operation_error.hpp>
#include <utility>

namespace vinc::osal {
namespace {
constexpr int max_ipv4_ttl = 255;
constexpr std::uint8_t multicast_first_octet = 224;
constexpr std::uint8_t multicast_last_octet = 239;

Result<Socket> open_receiver(IPv4Address group, std::uint16_t port, const MulticastOptions& options) {
    auto receiver = Socket::open(AddressFamily::IPv4, SocketType::Datagram);
    if (!receiver) {
        return std::unexpected(receiver.error());
    }

    if (options.share_port) {
        auto shared = receiver->set_option<socket_options::SharedDatagramPort>(true);
        if (!shared) {
            return std::unexpected(shared.error());
        }
    }

#if defined(__linux__)
    // Other processes can join the same group on a different interface.
    auto isolated = receiver->set_option<socket_options::MulticastAll>(false);
    if (!isolated) {
        return std::unexpected(isolated.error());
    }
#endif

    auto bound = receiver->bind_multicast(group, port, options.interface_address);
    if (!bound) {
        return std::unexpected(bound.error());
    }

    auto joined = receiver->join_multicast(group, options.interface_address);
    if (!joined) {
        return std::unexpected(joined.error());
    }

    return receiver;
}

Result<void> configure_sender(Socket& socket, const MulticastOptions& options) {
    auto route = socket.set_multicast_interface(options.interface_address);
    if (!route) {
        return route;
    }

    // Winsock applies loopback to the receiver (also our sender there).
    // POSIX applies it to the outgoing socket.
    auto loop = socket.set_option<socket_options::MulticastLoop>(true);
    if (!loop) {
        return loop;
    }

    return socket.set_option<socket_options::MulticastHops>(options.hops);
}
} // namespace

MulticastSocket::MulticastSocket(IpEndpoint destination) : destination_(destination) {
}

Result<MulticastSocket> MulticastSocket::open(IPv4Address group, std::uint16_t port, MulticastOptions options) {
    const auto octet = group.bytes.front();
    const auto local = options.interface_address;
    const bool invalid_interface = local != IPv4Address{} &&
                                   (local.bytes.front() == 0 || local.bytes.front() >= multicast_first_octet);
    if (octet < multicast_first_octet || octet > multicast_last_octet || port == 0 ||
        invalid_interface || options.hops < 0 || options.hops > max_ipv4_ttl) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::CreateSocket});
    }

    auto receiver = open_receiver(group, port, options);
    if (!receiver) {
        return std::unexpected(detail::operation_error(ErrorOperation::CreateSocket, receiver.error()));
    }

    // Keep every acquired socket under local ownership until setup succeeds.
    MulticastSocket endpoint(IpEndpoint{group, port});
    endpoint.receiver_ = std::move(*receiver);
#if defined(_WIN32)
    // Keep outbound traffic on the same local port as the Winsock membership.
    auto configured = configure_sender(endpoint.receiver_, options);
#else
    // POSIX listeners bind the group for filtering. Darwin rejects that
    // address as a source, so let a separate socket choose a unicast source.
    auto sender = Socket::open(AddressFamily::IPv4, SocketType::Datagram);
    if (!sender) {
        return std::unexpected(detail::operation_error(ErrorOperation::CreateSocket, sender.error()));
    }

    endpoint.sender_ = std::move(*sender);
    auto configured = configure_sender(endpoint.sender_, options);
#endif
    if (!configured) {
        return std::unexpected(detail::operation_error(ErrorOperation::CreateSocket, configured.error()));
    }

    return endpoint;
}

Result<std::size_t> MulticastSocket::try_send(std::span<const std::byte> data) {
    auto& socket = sender_ ? sender_ : receiver_;
    return socket.try_send_to(data, destination_);
}

Result<DatagramResult> MulticastSocket::try_receive_from(std::span<std::byte> buffer) {
    return receiver_.try_receive_from(buffer);
}

Result<void> MulticastSocket::close() {
    // Destroy both Socket states on return. Closing a native handle alone
    // leaves the state's Winsock runtime reference alive until destruction.
    auto receiver = std::move(receiver_);
    auto sender = std::move(sender_);
    auto receiver_closed = receiver.close();
    auto sender_closed = sender.close();
    if (!receiver_closed) {
        return receiver_closed;
    }

    return sender_closed;
}

MulticastSocket::operator bool() const noexcept {
    return static_cast<bool>(receiver_);
}
} // namespace vinc::osal
