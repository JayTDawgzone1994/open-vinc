#pragma once

// Single-owner transport for TCP frames and IPv4 multicast announcements.
// Connect and send only admit work. Poll supplies completion and peer failures.

#include <vinc/result.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vinc::network {
inline constexpr std::size_t max_frame_bytes = 65536;
inline constexpr std::size_t max_announcement_bytes = 1200;

using Connection = std::uint64_t;

struct Address {
    std::string ip;
    std::uint16_t port = 0;
    friend bool operator==(const Address&, const Address&) = default;
};

// The initiator stays the same after the nonblocking connect completes.
enum class Direction { Inbound, Outbound };

struct Event {
    enum class Kind { Connected, Frame, Closed, Announcement, Sent };
    Kind kind;
    Direction direction;
    Connection connection = 0;
    Address source;
    std::vector<std::byte> bytes;
    std::optional<Error> error;
};

class Transport {
public:
    Transport();
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    // TCP is required. A multicast failure leaves manual TCP available.
    Result<void> start(std::string_view interface_ip, std::uint16_t port);
    std::uint16_t port() const;
    bool discovering() const;
    std::optional<Error> discovery_error() const;
    Result<Connection> connect(const Address&);
    Result<void> announce(std::span<const std::byte>);
    Result<std::vector<Event>> poll(std::chrono::milliseconds timeout);

    // One bounded, owned frame per connection. Only Sent confirms a complete
    // local write. Peer delivery remains unknown even after Sent.
    bool writable(Connection) const;
    Result<void> send(Connection, std::span<const std::byte>);
    void close(Connection);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
