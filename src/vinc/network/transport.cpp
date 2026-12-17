#include "transport.hpp"

#include <vinc/config.hpp>
#include <vinc/osal/socket_poller.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <utility>

namespace vinc::network {
namespace {
using Clock = std::chrono::steady_clock;
using osal::ErrorCode;
using osal::ErrorOperation;
using osal::IpEndpoint;
using osal::IPv4Address;
using osal::Socket;
using osal::SocketEvents;
using osal::SocketPoller;
namespace options = osal::socket_options;

constexpr std::size_t header_bytes = 4;
constexpr std::size_t service_watches = 2; // TCP listener and optional UDP receiver.
constexpr int link_local_hops = 1;
constexpr auto bidirectional = SocketEvents::Readable | SocketEvents::Writable;

Result<Socket> open_socket(osal::SocketType type) {
    return Socket::open(osal::AddressFamily::IPv4, type);
}

Result<Socket> open_listener(const IpEndpoint& local) {
    auto listener = open_socket(osal::SocketType::Stream);
    if (!listener) {
        return std::unexpected(listener.error());
    }

    // Exclusive binding on Winsock, POSIX address reuse for a listener
    // restarting with old connections in TIME_WAIT. Never share the TCP port.
    auto policy = listener->set_option<options::ExclusiveAddressUse>(true);
    if (!policy && policy.error().is(ErrorCode::Unsupported)) {
        policy = listener->set_option<options::ReuseAddress>(true);
    }
    if (!policy) {
        return std::unexpected(policy.error());
    }

    auto bound = listener->bind(local);
    if (!bound) {
        return std::unexpected(bound.error());
    }

    auto listening = listener->listen(static_cast<int>(config::network_max_connections));
    if (!listening) {
        return std::unexpected(listening.error());
    }

    return listener;
}

Result<Socket> open_discovery(IPv4Address local, IPv4Address group) {
    auto receiver = open_socket(osal::SocketType::Datagram);
    if (!receiver) {
        return std::unexpected(receiver.error());
    }

    auto shared = receiver->set_option<options::SharedDatagramPort>(true);
    if (!shared) {
        return std::unexpected(shared.error());
    }

    // On Linux another listener can join the same group on a different
    // interface. Receive only the membership selected by this socket.
    auto filter = receiver->set_option<options::MulticastAll>(false);
    if (!filter && !filter.error().is(ErrorCode::Unsupported)) {
        return std::unexpected(filter.error());
    }

    auto bound = receiver->bind_multicast(group, config::network_discovery_port, local);
    if (!bound) {
        return std::unexpected(bound.error());
    }

    auto joined = receiver->join_multicast(group, local);
    if (!joined) {
        return std::unexpected(joined.error());
    }

    auto route = receiver->set_multicast_interface(local);
    if (!route) {
        return std::unexpected(route.error());
    }

    auto loop = receiver->set_option<options::MulticastLoop>(true);
    if (!loop) {
        return std::unexpected(loop.error());
    }

    auto hops = receiver->set_option<options::MulticastHops>(link_local_hops);
    if (!hops) {
        return std::unexpected(hops.error());
    }

    return receiver;
}

Address endpoint_address(const osal::SocketAddress& source) {
    // All sockets created by this transport are IPv4.
    const auto& endpoint = std::get<IpEndpoint>(source);
    return {std::get<IPv4Address>(endpoint.address).to_string(), endpoint.port};
}

// The length prefix excludes itself. Do not rely on host byte order,
// alignment or a native structure layout.
void encode_length(std::span<std::byte> header, std::size_t length) {
    for (auto& byte : header.first(header_bytes)) {
        byte = static_cast<std::byte>((length >> 24) & 0xff);
        length <<= 8;
    }
}

std::size_t decode_length(const std::array<std::byte, header_bytes>& header) {
    std::size_t length = 0;
    for (const auto byte : header) {
        length = (length << 8) | std::to_integer<unsigned>(byte);
    }
    return length;
}

struct Peer {
    Socket socket;
    Address address;
    osal::SocketRegistration registration;
    bool connecting = false;
    // A stalled partial read must expire even when writes keep progressing.
    Deadline read_deadline = Deadline::max();
    Deadline write_deadline = Deadline::max();
    std::array<std::byte, header_bytes> header{};
    std::vector<std::byte> incoming;
    std::size_t received = 0;
    std::vector<std::byte> outgoing;
    std::size_t sent = 0;

    Deadline deadline() const {
        return std::min(read_deadline, write_deadline);
    }

    Event event(Event::Kind kind) const {
        return {kind, registration.value, address, {}, {}};
    }

    Result<void> activate(std::vector<Event>& events) {
        // Winsock rejects TCP_NODELAY with WSAEINVAL while a nonblocking
        // connect is pending. Both paths reach here with an established TCP stream.
        auto no_delay = socket.set_option<options::NoDelay>(true);
        if (!no_delay) {
            return std::unexpected(no_delay.error());
        }

        connecting = false;
        write_deadline = Deadline::max();
        events.push_back(event(Event::Kind::Connected));
        return {};
    }

    Result<void> finish_connect(SocketPoller& poller, std::vector<Event>& events) {
        auto result = socket.finish_connect();
        if (!result) {
            return std::unexpected(result.error());
        }
        if (*result == osal::ConnectProgress::InProgress) {
            return {};
        }

        auto updated = poller.modify(registration, SocketEvents::Readable);
        if (!updated) {
            return std::unexpected(updated.error());
        }

        return activate(events);
    }

    // Never consume the beginning of a subsequent frame. One frame per
    // readiness event bounds service time for a continuously readable peer.
    Result<void> read(std::vector<Event>& events) {
        if (received < header.size()) {
            auto prefix = socket.try_receive(std::span(header).subspan(received));
            if (!prefix) {
                return std::unexpected(prefix.error());
            }
            if (prefix->eof) {
                return std::unexpected(Error{ErrorCode::PeerClosed, ErrorOperation::ReceiveSocket});
            }

            if (received == 0) {
                read_deadline = Clock::now() + config::network_io_timeout;
            }
            received += prefix->bytes;
            if (received < header.size()) {
                return {};
            }

            const auto size = decode_length(header);
            if (size == 0 || size > max_frame_bytes) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ReceiveSocket});
            }

            incoming.resize(size);
        }

        auto data = socket.try_receive(std::span(incoming).subspan(received - header.size()));
        if (!data) {
            return std::unexpected(data.error());
        }
        if (data->eof) {
            return std::unexpected(Error{ErrorCode::PeerClosed, ErrorOperation::ReceiveSocket});
        }

        received += data->bytes;
        if (received == header.size() + incoming.size()) {
            auto frame = event(Event::Kind::Frame);
            frame.bytes = std::move(incoming);
            events.push_back(std::move(frame));
            received = 0;
            read_deadline = Deadline::max();
        }
        return {};
    }

    Result<void> write(SocketPoller& poller, std::vector<Event>& events) {
        auto count = socket.try_send(std::span(outgoing).subspan(sent));
        if (!count) {
            return std::unexpected(count.error());
        }
        if (!*count) {
            return std::unexpected(Error{ErrorCode::PeerClosed, ErrorOperation::SendSocket});
        }

        sent += *count;
        if (sent != outgoing.size()) {
            return {};
        }

        events.push_back(event(Event::Kind::Sent));
        outgoing.clear();
        sent = 0;
        write_deadline = Deadline::max();
        return poller.modify(registration, SocketEvents::Readable);
    }

    Result<void> advance(SocketPoller& poller, SocketEvents ready, std::vector<Event>& events) {
        if (connecting) {
            return finish_connect(poller, events);
        }

        // Drain buffered input before treating Hangup as EOF.
        if (osal::has_event(ready, SocketEvents::Readable) ||
            osal::has_event(ready, SocketEvents::Hangup) || osal::has_event(ready, SocketEvents::Error)) {
            auto result = read(events);
            if (!result && !result.error().is(ErrorCode::WouldBlock)) {
                return result;
            }
        }

        if (!outgoing.empty() && osal::has_event(ready, SocketEvents::Writable)) {
            auto result = write(poller, events);
            if (!result && !result.error().is(ErrorCode::WouldBlock)) {
                return result;
            }
        }
        return {};
    }
};
}

struct Transport::State {
    IPv4Address local;
    std::uint16_t port = 0;
    Socket listener;
    osal::SocketRegistration incoming;
    Socket datagram;
    osal::SocketRegistration announcements;
    IpEndpoint group;
    std::optional<Error> multicast_error;
    std::map<Connection, Peer> peers;
    // The poller is destroyed before any registered socket.
    SocketPoller poller;

    explicit State(SocketPoller owner) : poller(std::move(owner)) {}

    Result<void> listen(std::uint16_t requested) {
        auto opened = open_listener({local, requested});
        if (!opened) {
            return std::unexpected(opened.error());
        }

        auto assigned = opened->local_address();
        if (!assigned) {
            return std::unexpected(assigned.error());
        }

        auto registration = poller.add(*opened, SocketEvents::Readable);
        if (!registration) {
            return std::unexpected(registration.error());
        }

        listener = std::move(*opened);
        incoming = *registration;
        port = std::get<IpEndpoint>(*assigned).port;
        return {};
    }

    Result<void> discover() {
        auto address = IPv4Address::parse(config::network_discovery_group);
        if (!address) {
            return std::unexpected(address.error());
        }

        auto opened = open_discovery(local, *address);
        if (!opened) {
            return std::unexpected(opened.error());
        }

        auto registration = poller.add(*opened, SocketEvents::Readable);
        if (!registration) {
            return std::unexpected(registration.error());
        }

        datagram = std::move(*opened);
        announcements = *registration;
        group = {*address, config::network_discovery_port};
        return {};
    }

    void receive_announcement(std::vector<Event>& events) {
        std::array<std::byte, max_announcement_bytes> bytes;
        auto result = datagram.try_receive_from(bytes);
        if (!result) {
            if (!result.error().is(ErrorCode::WouldBlock)) {
                multicast_error = result.error();
                (void)poller.remove(announcements);
                (void)datagram.close();
            }
            return;
        }
        if (result->data.truncated || !result->data.bytes) {
            return;
        }

        Event received{Event::Kind::Announcement, 0, endpoint_address(result->sender), {}, {}};
        received.bytes.assign(bytes.data(), bytes.data() + result->data.bytes);
        events.push_back(std::move(received));
    }

    Result<Connection> track(Socket socket, Address remote, bool connecting) {
        auto registration = poller.add(socket, connecting ? SocketEvents::Writable : SocketEvents::Readable);
        if (!registration) {
            return std::unexpected(registration.error());
        }

        // A registration ID belongs to one watch, even after descriptor reuse.
        auto& peer = peers[registration->value];
        peer.socket = std::move(socket);
        peer.address = std::move(remote);
        peer.registration = *registration;
        peer.connecting = connecting;
        if (connecting) {
            peer.write_deadline = Clock::now() + config::network_io_timeout;
        }
        return registration->value;
    }

    Result<void> accept(std::vector<Event>& events) {
        auto socket = listener.try_accept();
        if (!socket) {
            if (socket.error().is(ErrorCode::WouldBlock) || socket.error().is(ErrorCode::ConnectionReset)) {
                return {};
            }

            return std::unexpected(socket.error());
        }
        if (peers.size() >= config::network_max_connections) {
            return {}; // Drop this excess connection, never evict an active peer.
        }

        auto address = socket->peer_address();
        if (!address) {
            return {}; // A peer may leave while accept completes.
        }

        auto id = track(std::move(*socket), endpoint_address(*address), false);
        if (!id) {
            return std::unexpected(id.error());
        }

        auto ready = peers.at(*id).activate(events);
        if (!ready) {
            retire(*id, ready.error(), events);
        }
        return {};
    }

    void retire(Connection id, const Error& reason, std::vector<Event>& events) {
        const auto& peer = peers.at(id);
        auto closed = peer.event(Event::Kind::Closed);
        closed.error = reason;
        events.push_back(std::move(closed));
        (void)poller.remove(peer.registration);
        peers.erase(id);
    }

    Result<void> dispatch(osal::SocketReadyEvent ready, std::vector<Event>& events) {
        if (ready.registration == incoming) {
            return accept(events);
        }
        if (ready.registration == announcements) {
            receive_announcement(events);
            return {};
        }

        auto found = peers.find(ready.registration.value);
        if (found != peers.end()) {
            auto result = found->second.advance(poller, ready.events, events);
            if (!result) {
                retire(found->first, result.error(), events);
            }
        }
        return {};
    }
};

Transport::Transport() = default;
Transport::~Transport() = default;

Result<void> Transport::start(std::string_view interface_ip, std::uint16_t port) {
    if (state_) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::ListenSocket});
    }

    auto owner = SocketPoller::create(config::network_max_connections + service_watches);
    if (!owner) {
        return std::unexpected(owner.error());
    }

    auto state = std::make_unique<State>(std::move(*owner));
    if (!interface_ip.empty()) {
        auto local = IPv4Address::parse(interface_ip);
        if (!local) {
            return std::unexpected(local.error());
        }

        if (local->bytes.front() == 0 || local->bytes.front() >= 224) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::BindSocket});
        }

        state->local = *local;
    }

    auto listening = state->listen(port);
    if (!listening) {
        return listening;
    }

    auto discovery = state->discover();
    if (!discovery) {
        state->multicast_error = discovery.error();
    }
    state_ = std::move(state);
    return {};
}

std::uint16_t Transport::port() const {
    return state_ ? state_->port : 0;
}

bool Transport::discovering() const {
    return state_ && state_->datagram;
}

std::optional<Error> Transport::discovery_error() const {
    if (!state_) {
        return Error{ErrorCode::Closed, ErrorOperation::BindSocket};
    }

    return state_->multicast_error;
}

Result<Connection> Transport::connect(const Address& address) {
    if (!state_) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::ConnectSocket});
    }
    if (state_->peers.size() >= config::network_max_connections) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::ConnectSocket});
    }

    auto ip = IPv4Address::parse(address.ip);
    if (!ip) {
        return std::unexpected(ip.error());
    }
    if (!address.port || ip->bytes.front() == 0 || ip->bytes.front() >= 224) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ConnectSocket});
    }

    auto socket = open_socket(osal::SocketType::Stream);
    if (!socket) {
        return std::unexpected(socket.error());
    }

    if (state_->local != IPv4Address{}) {
        auto bound = socket->bind(IpEndpoint{state_->local, 0});
        if (!bound) {
            return std::unexpected(bound.error());
        }
    }

    auto attempt = socket->try_connect(IpEndpoint{*ip, address.port});
    if (!attempt) {
        return std::unexpected(attempt.error());
    }

    // Even immediate success is reported by poll after the caller records its ID.
    return state_->track(std::move(*socket), address, true);
}

Result<void> Transport::announce(std::span<const std::byte> bytes) {
    if (auto error = discovery_error()) {
        return std::unexpected(*error);
    }
    if (bytes.empty() || bytes.size() > max_announcement_bytes) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::SendSocket});
    }

    auto sent = state_->datagram.try_send_to(bytes, state_->group);
    if (!sent) {
        return std::unexpected(sent.error());
    }
    if (*sent != bytes.size()) {
        return std::unexpected(Error{ErrorCode::MessageTooLarge, ErrorOperation::SendSocket});
    }

    return {};
}

Result<std::vector<Event>> Transport::poll(std::chrono::milliseconds timeout) {
    if (!state_) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::WaitSocket});
    }

    const auto now = Clock::now();
    const auto maximum = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline::max() - now);
    auto deadline = now + std::clamp(timeout, std::chrono::milliseconds::zero(), maximum);
    for (const auto& entry : state_->peers) {
        deadline = std::min(deadline, entry.second.deadline());
    }

    std::array<osal::SocketReadyEvent, config::network_poll_events> ready;
    auto count = state_->poller.wait_until(ready, deadline);
    if (!count && !count.error().is(ErrorCode::Timeout)) {
        return std::unexpected(count.error());
    }

    std::vector<Event> events;
    const auto cutoff = Clock::now();
    auto next = state_->peers.begin();
    while (next != state_->peers.end()) {
        const auto& [id, peer] = *next++;
        if (peer.deadline() <= cutoff) {
            auto operation = ErrorOperation::SendSocket;
            if (peer.connecting) {
                operation = ErrorOperation::ConnectSocket;
            } else if (peer.read_deadline <= cutoff) {
                operation = ErrorOperation::ReceiveSocket;
            }
            state_->retire(id, Error{ErrorCode::Timeout, operation}, events);
        }
    }

    for (std::size_t i = 0; i < count.value_or(0); ++i) {
        auto result = state_->dispatch(ready[i], events);
        if (!result) {
            return std::unexpected(result.error());
        }
    }
    return events;
}

bool Transport::writable(Connection id) const {
    if (!state_) {
        return false;
    }

    const auto peer = state_->peers.find(id);
    return peer != state_->peers.end() && !peer->second.connecting && peer->second.outgoing.empty();
}

Result<void> Transport::send(Connection id, std::span<const std::byte> bytes) {
    if (!state_ || !state_->peers.contains(id)) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::SendSocket});
    }
    if (bytes.empty() || bytes.size() > max_frame_bytes) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::SendSocket});
    }
    if (!writable(id)) {
        return std::unexpected(Error{ErrorCode::WouldBlock, ErrorOperation::SendSocket});
    }

    auto& peer = state_->peers.at(id);
    peer.outgoing.resize(header_bytes + bytes.size());
    auto updated = state_->poller.modify(peer.registration, bidirectional);
    if (!updated) {
        close(id);
        return updated;
    }

    encode_length(peer.outgoing, bytes.size());
    std::copy(bytes.begin(), bytes.end(), peer.outgoing.begin() + header_bytes);
    peer.write_deadline = Clock::now() + config::network_io_timeout;
    return {};
}

void Transport::close(Connection id) {
    if (state_ && state_->peers.contains(id)) {
        (void)state_->poller.remove({id});
        state_->peers.erase(id);
    }
}
}
