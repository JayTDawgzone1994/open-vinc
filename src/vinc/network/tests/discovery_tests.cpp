// Exercise degraded discovery against real loopback TCP and UDP sockets.
#include "transport_support.hpp"
#include "discovery_faults.hpp"
#include "protocol.hpp"
#include <vinc/message_bus/detail/runtime.hpp>
#include <vinc/network/service.hpp>
#include <array>

namespace {
using testing::Fault;
using osal::ErrorCode;
using osal::ErrorOperation;

void check_disabled(Transport& app, ErrorCode code, ErrorOperation operation) {
    require(testing::pending == Fault::None, "fault was not reached");
    const auto error = app.discovery_error();
    require(!app.discovering() && error && error->is(code) && error->is_operation(operation),
            "missing discovery failure");
    if (operation == ErrorOperation::CreateSocket) {
        const auto native = osal::native_error(std::make_error_code(std::errc::address_not_available));
        const vinc::Error cause{code, ErrorOperation::SetSocketOption, native};
        require(error->native == native && error->causes().size() == 1 &&
                error->causes().front() == cause.record() && !error->truncated(),
                "endpoint creation lost its cause or native diagnostic");
    }

    const auto result = app.announce(Bytes{std::byte{1}});
    require(!result && result.error() == *error, "announce lost the discovery error");
}

void exchange_frame(Transport& sender, Connection outgoing, Transport& listener, Connection incoming) {
    const Bytes payload{std::byte{0x51}};
    take(sender.send(outgoing, payload), "queue manual TCP frame");
    require(next(sender, Kind::Sent).connection == outgoing, "manual TCP write");
    const auto frame = next(listener, Kind::Frame);
    require(frame.connection == incoming && frame.bytes == payload, "manual TCP delivery");
}

void retry_send(Transport& app) {
    const Bytes beacon{std::byte{0x41}};
    testing::pending = Fault::Send;
    const auto failed = app.announce(beacon);
    require(!failed && failed.error().is(ErrorCode::Closed) &&
            failed.error().is_operation(ErrorOperation::SendSocket), "report single send failure");
    require(testing::pending == Fault::None && app.discovering() && !app.discovery_error(),
            "single send failure disabled discovery");

    take(app.announce(beacon), "retry announcement");
    testing::pending = Fault::ReceiveWouldBlock;
    const auto end = Clock::now() + wait_budget;
    while (Clock::now() < end) {
        for (const auto& event : take(app.poll(short_poll), "receive retry")) {
            if (event.kind == Kind::Announcement && event.bytes == beacon && event.source.ip == loopback) {
                require(testing::pending == Fault::None && app.discovering() && !app.discovery_error(),
                        "WouldBlock must preserve the discovery watch");
                return;
            }
        }
    }

    throw std::runtime_error("missing announcement after retry");
}

void receive_failure(Transport& app) {
    retry_send(app);
    take(app.announce(Bytes{std::byte{0x42}}), "trigger receive");
    testing::pending = Fault::Receive;
    const auto end = Clock::now() + wait_budget;
    while (app.discovering() && Clock::now() < end) {
        take(app.poll(short_poll), "poll during receiver failure");
    }

    check_disabled(app, ErrorCode::Closed, ErrorOperation::ReceiveSocket);
}

// Keep the same pair of TCP listeners, pollers and connected sockets in every
// sample. The peer never owns a discovery endpoint, even in the control run.
std::size_t connected_resources(Fault fault) {
    Transport listener;
    testing::pending = fault == Fault::Receive ? Fault::None : fault;
    take(listener.start(loopback, 0), "start listener");
    if (fault == Fault::Open) {
        check_disabled(listener, ErrorCode::AddressNotAvailable, ErrorOperation::CreateSocket);
    } else if (fault == Fault::Registration) {
        check_disabled(listener, ErrorCode::InvalidArgument, ErrorOperation::RegisterSocket);
    } else {
        require(listener.discovering(), "receive test requires live discovery");
    }

    Transport peer;
    testing::pending = Fault::Open;
    take(peer.start(loopback, 0), "start TCP-only peer");
    check_disabled(peer, ErrorCode::AddressNotAvailable, ErrorOperation::CreateSocket);
    const auto outgoing = take(peer.connect({loopback, listener.port()}), "manual TCP connect");
    require(next(peer, Kind::Connected).connection == outgoing, "connect completion");
    const auto incoming = next(listener, Kind::Connected).connection;

    if (fault == Fault::Receive) {
        receive_failure(listener);
    }

    const auto live = native_resource_count();
    exchange_frame(peer, outgoing, listener, incoming);
    exchange_frame(listener, incoming, peer, outgoing);
    if (fault == Fault::Receive) {
        check_disabled(listener, ErrorCode::Closed, ErrorOperation::ReceiveSocket);
    }

    return live;
}

void check_rollback() {
    const auto tcp_only = connected_resources(Fault::Open);
    const auto registration = connected_resources(Fault::Registration);
    const auto receive = connected_resources(Fault::Receive);
    if (registration != tcp_only || receive != tcp_only) {
        std::cerr << "Live resources: TCP only=" << tcp_only << " registration failure=" << registration
                  << " receive failure=" << receive << '\n';
        throw std::runtime_error("discovery resources still live before TCP shutdown");
    }
}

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

std::shared_ptr<vinc::message_bus::Client> discovery_client() {
    // No central process is needed for discovery. Fail demand scans immediately.
    namespace bus = vinc::message_bus;
    bus::detail::ControlTransport control;
    control.close = [] {};
    control.send = [](vinc::control::Frame) -> vinc::Result<void> {
        return std::unexpected(vinc::Error{bus::ErrorCode::Closed, bus::ErrorOperation::Submit});
    };
    return take(bus::detail::RuntimeAccess::create(std::move(control)), "test client");
}

void service_retry() {
    auto client = discovery_client();
    Transport observer;
    take(observer.start(loopback, 0), "start observer");
    const auto port = available_port();
    Service service;
    take(service.start(*client, {"--name", "retry", "--vid", "42", "--interface", loopback,
                                "--port", std::to_string(port)}, nullptr), "start service");
    testing::pending = Fault::Send;
    const auto earliest_retry = Clock::now() + vinc::config::network_announcement_interval;
    take(service.poll(), "first announcement");
    const auto status = take(service.command({"status"}), "send diagnostic");
    const vinc::Error expected{ErrorCode::Closed, ErrorOperation::SendSocket};
    require(testing::pending == Fault::None && status.contains("discovery=1") &&
            status.contains(vinc::error_to_string(expected)), "failed send must be visible and retryable");

    const auto beacon = wire::identity(wire::Kind::Beacon, {"retry", 42, port});
    const auto end = Clock::now() + vinc::config::network_announcement_interval + wait_budget;
    while (Clock::now() < end) {
        take(service.poll(), "advance service");
        for (const auto& event : take(observer.poll(short_poll), "wait for scheduled beacon")) {
            if (event.kind == Kind::Announcement && event.bytes == beacon && event.source.ip == loopback) {
                require(Clock::now() >= earliest_retry, "service retried before the next announcement interval");
                std::cout << "PASS: next service announcement recovered after one send failure\n";
                return;
            }
        }
    }

    throw std::runtime_error("service did not retry its announcement");
}

// Use a raw sender to choose the UDP source independently of the platform's
// multicast backend. The observer checks the actual datagram delivered locally.
void send_beacon(osal::Socket& sender, std::uint16_t source_port, Transport& observer,
                 const wire::Identity& identity) {
    const auto group = take(osal::IPv4Address::parse(vinc::config::network_discovery_group), "parse group");
    const osal::IpEndpoint target{group, vinc::config::network_discovery_port};
    const auto bytes = wire::identity(wire::Kind::Beacon, identity);
    const auto deadline = Clock::now() + wait_budget;
    const auto sent = take(sender.send_to_until(bytes, target, deadline), "inject beacon");
    require(sent == bytes.size(), "partial beacon");
    while (Clock::now() < deadline) {
        for (const auto& event : take(observer.poll(short_poll), "observe beacon source")) {
            if (event.kind == Kind::Announcement && event.bytes == bytes) {
                require(event.source == Address{loopback, source_port}, "wrong UDP source for beacon");
                return;
            }
        }
    }

    throw std::runtime_error("missing injected beacon");
}

std::string wait_for_peer(Service& service, const std::string& row) {
    const auto deadline = Clock::now() + wait_budget;
    std::string peers;
    while (Clock::now() < deadline) {
        take(service.poll(), "process discovery");
        peers = take(service.command({"peers"}), "read peers");
        if (("\n" + peers).contains("\n" + row + "\n")) {
            return peers;
        }
    }

    throw std::runtime_error("missing peer row: " + row + "\nobserved: " + peers);
}

void service_address(std::uint16_t requested_source) {
    auto sender = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Datagram), "UDP source");
    if (requested_source != 0) {
        take(sender.set_option<osal::socket_options::SharedDatagramPort>(true), "share discovery port");
    }

    const auto local = osal::IPv4Address::loopback();
    take(sender.bind(osal::IpEndpoint{local, requested_source}), "bind UDP source");
    take(sender.set_multicast_interface(local), "select loopback");
    take(sender.set_option<osal::socket_options::MulticastLoop>(true), "enable loopback");
    const auto bound = take(sender.local_address(), "assigned UDP source");
    const auto source = std::get<osal::IpEndpoint>(bound).port;
    const bool matches_discovery = source == vinc::config::network_discovery_port;
    require(source && matches_discovery == (requested_source != 0), "unexpected UDP source port");

    Transport peer;
    take(peer.start(loopback, available_port(source)), "start advertised peer");
    require(peer.discovering(), "beacon observer unavailable");
    auto client = discovery_client();
    Service service;
    take(service.start(*client, {"--name", "observer", "--vid", "41", "--interface", loopback,
                                 "--port", std::to_string(available_port())}, nullptr), "start observer service");

    const wire::Identity identity{"candidate", 51, peer.port()};
    send_beacon(sender, source, peer, identity);
    const auto address = std::string(" at ") + loopback + ":" + std::to_string(peer.port());
    wait_for_peer(service, "candidate discovered vid=51" + address);

    // A catalog request must dial the advertised listener without a manual
    // endpoint. Complete the handshake before introducing a second VID.
    take(service.command({"topics", identity.name}), "request discovered catalog");
    const auto connection = next(peer, Kind::Connected).connection;
    take(peer.send(connection, wire::identity(wire::Kind::Hello, identity)), "reply with advertised identity");
    require(next(peer, Kind::Sent).connection == connection, "send peer Hello");
    const auto connected = std::string("candidate connected vid=51 ip=") + loopback + " rx=0 tx=0";
    wait_for_peer(service, connected);

    send_beacon(sender, source, peer, {"candidate", 52, peer.port()});
    const auto peers = wait_for_peer(service, "candidate conflict vid=51" + address + " vid=52" + address);
    require(peers.contains(connected), "conflict displaced the connected VID");
    std::cout << "PASS: UDP source=" << source << " selected TCP=" << peer.port()
              << " and retained VID after name conflict\n";
}

void discovery_failures() {
    service_address(vinc::config::network_discovery_port);
    service_address(0);
    service_retry();
    check_rollback();
    const auto before = native_resource_count();
    constexpr unsigned rounds = 10;
    for (unsigned i = 0; i < rounds; ++i) {
        check_rollback();
    }

    const auto after = native_resource_count();
    std::cout << "Discovery failure rounds=" << rounds
              << " native resources before=" << before << " after=" << after << '\n';
    require(after <= before, "resource leak across failed discovery lifetimes");
}
}

int main() {
    try {
        run_with_stable_socket_runtime(discovery_failures);
        std::cout << "PASS: endpoint rollback, retry, receive failure and TCP continuity\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
