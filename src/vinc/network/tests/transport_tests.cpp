// Real loopback sockets. A raw OSAL peer controls frame boundaries and
// failures independently of the transport's own encoder.
#include "transport_support.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace {
void require_idle(Transport& transport) {
    for (const auto& event : take(transport.poll(short_poll), "poll idle")) {
        require(event.kind == Kind::Announcement, "unexpected connection event");
    }
}

void inject_invalid_datagrams(const Bytes& over_limit) {
    auto raw = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Datagram), "open UDP");
    take(raw.set_multicast_interface(osal::IPv4Address::loopback()), "route multicast to loopback");
    take(raw.set_option<osal::socket_options::MulticastLoop>(true), "enable UDP multicast loop");
    const auto group = take(osal::IPv4Address::parse(vinc::config::network_discovery_group), "parse group");
    const osal::IpEndpoint endpoint{group, vinc::config::network_discovery_port};
    const auto empty = take(raw.send_to_until({}, endpoint, Clock::now() + wait_budget), "send empty datagram");
    require(empty == 0, "inject empty datagram");
    const auto sent = take(raw.send_to_until(over_limit, endpoint, Clock::now() + wait_budget),
                           "send oversized datagram");
    require(sent == over_limit.size(), "inject complete oversized datagram");
}

void receive_announcement(Transport& app, const Bytes& message, const Bytes& truncated) {
    const auto deadline = Clock::now() + wait_budget;
    while (Clock::now() < deadline) {
        for (const auto& event : take(app.poll(short_poll), "receive multicast")) {
            require(event.kind == Kind::Announcement, "unexpected multicast event");
            require(!event.bytes.empty(), "empty UDP delivered");
            require(event.bytes.size() <= max_announcement_bytes, "oversized UDP delivered");
            require(event.bytes != truncated, "truncated UDP delivered");
            if (event.bytes == message) {
                require(event.source.ip == loopback, "wrong multicast source interface");
                return;
            }
        }
    }

    throw std::runtime_error("all group members must receive each announcement");
}

void multicast_round(std::size_t round) {
    std::array<Transport, 3> apps;
    for (auto& app : apps) {
        take(app.start(loopback, 0), "start multicast receiver");
        if (auto error = app.discovery_error()) {
            throw std::runtime_error("discovery unavailable: " + vinc::error_to_string(*error));
        }

        require(app.discovering(), "multicast enabled");
    }

    const Bytes over_limit(max_announcement_bytes + 1, std::byte{0xff});
    const Bytes truncated(max_announcement_bytes, std::byte{0xff});
    require(!apps.front().announce(over_limit), "reject oversized announcement");
    require(!apps.front().announce({}), "reject empty announcement");
    inject_invalid_datagrams(over_limit);

    // A previous sender or a delayed packet from a prior round cannot
    // satisfy the next sender's delivery check, including its own loopback.
    for (std::size_t sender = 0; sender < apps.size(); ++sender) {
        const auto tag = static_cast<std::byte>(round * apps.size() + sender);
        const Bytes message(max_announcement_bytes, tag);
        take(apps[sender].announce(message), "send multicast");
        for (auto& receiver : apps) {
            receive_announcement(receiver, message, truncated);
        }
    }
}

void multicast() {
    // Warm up native socket providers before sampling process-wide resources.
    multicast_round(0);
    const auto before = native_resource_count();
    constexpr std::size_t restart_rounds = 20;
    for (std::size_t round = 1; round <= restart_rounds; ++round) {
        multicast_round(round);
    }

    const auto after = native_resource_count();
    std::cout << "Multicast restart rounds=" << restart_rounds
              << " native resources before=" << before << " after=" << after << '\n';
    require(after <= before, "multicast transports leaked native resources");
}

void framed_stream() {
    Transport listener;
    Transport sender;
    require(!listener.start("not an address", 0), "invalid interface");
    require(!listener.start("0.0.0.0", 0), "reject explicit wildcard interface");
    require(!listener.start("239.0.0.1", 0), "multicast interface");
    take(listener.start(loopback, 0), "start TCP");
    require(listener.port() != 0, "listener port");
    require(!sender.start(loopback, listener.port()), "duplicate listener");
    take(sender.start(loopback, 0), "start second TCP");
    require(!sender.connect({"0.0.0.0", listener.port()}), "reject wildcard peer");
    require(!sender.connect({loopback, 0}), "reject port zero");

    const Address destination{loopback, listener.port()};
    const auto outgoing = take(sender.connect(destination), "begin connect");
    require(!sender.writable(outgoing), "no writes before connect completion");
    const auto connected = next(sender, Kind::Connected);
    require(connected.connection == outgoing && connected.source == destination &&
            connected.direction == Direction::Outbound, "connect identity");
    const auto incoming = next(listener, Kind::Connected).connection;

    const Bytes full(max_frame_bytes, std::byte{0x3c});
    Bytes buffer = full;
    require(!sender.send(outgoing, {}), "reject empty frame");
    require(!sender.send(outgoing, Bytes(max_frame_bytes + 1)), "reject oversized frame");
    take(sender.send(outgoing, buffer), "enqueue max frame");
    buffer.front() = std::byte{0xff};
    require(!sender.writable(outgoing), "one outstanding frame per peer");
    const auto busy = sender.send(outgoing, buffer);
    require(!busy && busy.error().is(osal::ErrorCode::WouldBlock), "backpressure preserves existing frame");
    require(next(sender, Kind::Sent).connection == outgoing && sender.writable(outgoing), "send completion");
    const auto received = next(listener, Kind::Frame);
    require(received.connection == incoming && received.bytes == full, "owned frame bytes");
    require_idle(sender);

    const Bytes reply{std::byte{0}};
    take(listener.send(incoming, reply), "enqueue response");
    require(next(listener, Kind::Sent, wait_budget, 0ms).connection == incoming, "nonblocking poll write");
    require(next(sender, Kind::Frame, wait_budget, 0ms).bytes == reply, "nonblocking poll read");
    sender.close(outgoing);
    require(!sender.writable(outgoing) && !sender.send(outgoing, full), "closed handle");
    require(next(listener, Kind::Closed).connection == incoming, "disconnect");
    require_idle(listener);

    const auto retry = take(sender.connect(destination), "reconnect");
    require(retry != outgoing && next(sender, Kind::Connected).connection == retry, "fresh outgoing ID");
    const auto retry_peer = next(listener, Kind::Connected).connection;
    require(retry_peer != incoming, "fresh accepted ID");
    sender.close(outgoing);
    require(sender.writable(retry), "old close cannot affect new connection");
}

void connection_refused() {
    Transport client;
    take(client.start(loopback, 0), "start connection-refusal probe");
    auto socket = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "reserve port");
    take(socket.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}), "bind temporary port");
    const auto local = take(socket.local_address(), "query temporary port");
    const auto port = std::get<osal::IpEndpoint>(local).port;
    take(socket.close(), "release temporary port");

    // Refusal may be immediate or pending. In either case a socket-option
    // failure must not hide the actual connection result on Winsock.
    auto attempt = client.connect({loopback, port});
    if (!attempt) {
        if (!attempt.error().is(osal::ErrorCode::ConnectionRefused)) {
            throw std::runtime_error("expected immediate refusal, got " + vinc::error_to_string(attempt.error()));
        }

        return;
    }

    auto closed = next(client, Kind::Closed, vinc::config::network_io_timeout + wait_budget);
    require(closed.direction == Direction::Outbound && closed.source == Address{loopback, port},
            "refusal must identify the attempted endpoint");
    require(closed.connection == *attempt && closed.error && closed.error->is(osal::ErrorCode::ConnectionRefused),
            "pending connect must report actual refusal");
    require(!client.writable(*attempt), "refused peer must be retired");
}

osal::Socket connect_raw(const Transport& server) {
    auto raw = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "raw TCP");
    const osal::IpEndpoint destination{osal::IPv4Address::loopback(), server.port()};
    take(raw.connect_until(destination, Clock::now() + wait_budget), "connect raw TCP");
    return raw;
}

void write(osal::Socket& raw, std::initializer_list<std::byte> bytes) {
    std::span<const std::byte> pending(bytes);
    const auto deadline = Clock::now() + wait_budget;
    while (!pending.empty()) {
        const auto sent = take(raw.send_until(pending, deadline), "send raw bytes");
        require(sent > 0, "raw stream closed");
        pending = pending.subspan(sent);
    }
}

void controlled_input() {
    Transport listener;
    take(listener.start(loopback, 0), "start controlled input");
    auto raw = connect_raw(listener);
    const auto id = next(listener, Kind::Connected).connection;
    using B = std::byte;
    write(raw, {B{0}, B{0}});
    require_idle(listener);
    write(raw, {B{0}, B{2}, B{1}});
    require_idle(listener);
    write(raw, {B{2}, B{0}, B{0}, B{0}, B{1}, B{3}});
    require(next(listener, Kind::Frame).bytes == Bytes{B{1}, B{2}}, "assemble split frame");
    require(next(listener, Kind::Frame).bytes == Bytes{B{3}}, "preserve coalesced successor");

    write(raw, {B{0}, B{1}, B{0}, B{1}});
    const auto rejected = next(listener, Kind::Closed);
    require(rejected.connection == id && rejected.error && rejected.error->is(osal::ErrorCode::InvalidArgument),
            "oversize prefix rejected immediately");
    auto partial = connect_raw(listener);
    const auto truncated = next(listener, Kind::Connected).connection;
    write(partial, {B{0}, B{0}, B{0}, B{2}, B{1}});
    take(partial.shutdown(osal::ShutdownDirection::Write), "half-close partial frame");
    require(next(listener, Kind::Closed).connection == truncated, "discard partial frame on EOF");

    auto empty = connect_raw(listener);
    const auto zero = next(listener, Kind::Connected).connection;
    write(empty, {B{0}, B{0}, B{0}, B{0}});
    require(next(listener, Kind::Closed).connection == zero, "reject zero-length prefix");
}

void partial_read_timeout() {
    Transport listener;
    take(listener.start(loopback, 0), "start timeout test");
    auto stalled = connect_raw(listener);
    const auto waiting = next(listener, Kind::Connected).connection;
    write(stalled, {std::byte{0}});
    require_idle(listener);

    auto healthy = connect_raw(listener);
    const auto other = next(listener, Kind::Connected).connection;
    using B = std::byte;
    write(healthy, {B{0}, B{0}, B{0}, B{1}, B{4}});
    require(next(listener, Kind::Frame).connection == other, "stalled reader does not block peers");
    const auto closed = next(listener, Kind::Closed, vinc::config::network_io_timeout + wait_budget);
    require(closed.connection == waiting && closed.direction == Direction::Inbound && closed.error &&
            closed.error->is(osal::ErrorCode::Timeout) &&
            closed.error->is_operation(osal::ErrorOperation::ReceiveSocket),
            "stalled partial frame must expire");
    require(listener.writable(other), "no frame deadline for idle peer");
}

void blocked_write_timeout() {
    Transport listener;
    take(listener.start(loopback, 0), "start backpressure test");
    auto slow = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "slow reader");
    constexpr int receive_buffer_bytes = 4096;
    take(slow.set_option<osal::socket_options::ReceiveBuffer>(receive_buffer_bytes), "limit receive buffer");
    const osal::IpEndpoint destination{osal::IPv4Address::loopback(), listener.port()};
    take(slow.connect_until(destination, Clock::now() + wait_budget), "connect slow reader");
    const auto id = next(listener, Kind::Connected).connection;

    // The peer deliberately never drains TCP. Bound both offered data and
    // elapsed time even when the OS allocates a larger buffer than requested.
    constexpr std::size_t max_attempts = 1024;
    std::size_t completed = 0;
    const Bytes block(max_frame_bytes, std::byte{0x5a});
    const auto deadline = Clock::now() + vinc::config::network_io_timeout + wait_budget;
    while (Clock::now() < deadline) {
        if (listener.writable(id)) {
            require(completed < max_attempts, "could not induce TCP backpressure");
            take(listener.send(id, block), "queue frame for slow reader");
        }
        for (const auto& event : take(listener.poll(short_poll), "poll slow reader")) {
            if (event.kind == Kind::Announcement) {
                continue;
            }
            require(event.connection == id, "wrong slow-reader connection");
            if (event.kind == Kind::Closed) {
                require(event.error && event.error->is(osal::ErrorCode::Timeout), "stalled write must expire");
                require(!listener.writable(id), "write timeout retires connection");
                return;
            }
            require(event.kind == Kind::Sent, "unexpected slow-reader event");
            ++completed;
        }
    }
    throw std::runtime_error("stalled writer did not time out");
}
}

int main(int argc, char** argv) {
    try {
        const std::string_view suite = argc == 2 ? argv[1] : "";
        require(argc == 1 || suite == "multicast" || suite == "tcp", "expected multicast or tcp");
        if (suite != "tcp") {
            run_with_stable_socket_runtime(multicast);
            std::cout << "PASS: three-way loopback multicast, datagram bounds and resource cleanup\n";
        }
        if (suite == "multicast") {
            return 0;
        }

        framed_stream();
        std::cout << "PASS: bidirectional framed TCP, bounded admission and reconnect\n";
        connection_refused();
        std::cout << "PASS: immediate or pending connect failure preserves refusal\n";
        controlled_input();
        std::cout << "PASS: split, coalesced, invalid and truncated TCP frames\n";
        partial_read_timeout();
        std::cout << "PASS: stalled frame expiry with another active peer\n";
        blocked_write_timeout();
        std::cout << "PASS: write expiry against a peer that never reads\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
