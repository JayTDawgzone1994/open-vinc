#pragma once

#include <vinc/osal/socket.hpp>
#include <cstdint>

namespace vinc::osal {
struct MulticastOptions {
    IPv4Address interface_address{}; // All zero selects the OS default.
    int hops = 1;
    bool share_port = false;
};

// One IPv4 group and destination port. The sender's source port is not part
// of the contract. SocketPoller monitors only incoming datagrams.
class MulticastSocket {
public:
    MulticastSocket(const MulticastSocket&) = delete;
    MulticastSocket& operator=(const MulticastSocket&) = delete;
    MulticastSocket(MulticastSocket&&) noexcept = default;
    MulticastSocket& operator=(MulticastSocket&&) noexcept = default;

    [[nodiscard]] static Result<MulticastSocket> open(
        IPv4Address group, std::uint16_t port, MulticastOptions options = {});
    [[nodiscard]] Result<std::size_t> try_send(std::span<const std::byte> data);
    [[nodiscard]] Result<DatagramResult> try_receive_from(std::span<std::byte> buffer);
    [[nodiscard]] Result<void> close();
    explicit operator bool() const noexcept;

private:
    friend class SocketPoller;
    explicit MulticastSocket(IpEndpoint destination);

    SocketAddress destination_;
    Socket receiver_;
    Socket sender_; // Empty when the receiver can also send.
};
} // namespace vinc::osal
