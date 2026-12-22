// Exercise degraded discovery against real loopback TCP and UDP sockets.
#include "transport_support.hpp"
#include "discovery_faults.hpp"
#include "protocol.hpp"
#include <vinc/message_bus/detail/runtime.hpp>
#include <vinc/network/service.hpp>

namespace {
using testing::Fault;
using osal::ErrorCode;
using osal::ErrorOperation;

void check_disabled(Transport& app, ErrorCode code, ErrorOperation operation) {
    require(testing::pending == Fault::None, "fault was not reached");
    const auto error = app.discovery_error();
    require(!app.discovering() && error && error->is(code) && error->is_operation(operation),
            "missing discovery failure");
    const auto result = app.announce(Bytes{std::byte{1}});
    require(!result && result.error().is(code) && result.error().is_operation(operation),
            "announce lost the discovery error");
}

void exchange_frame(Transport& sender, Connection outgoing, Transport& listener, Connection incoming) {
    const Bytes payload{std::byte{0x51}};
    take(sender.send(outgoing, payload), "queue manual TCP frame");
    require(next(sender, Kind::Sent).connection == outgoing, "manual TCP write");
    const auto frame = next(listener, Kind::Frame);
    require(frame.connection == incoming && frame.bytes == payload, "manual TCP delivery");
}

void setup_failure(Fault fault) {
    Transport listener;
    testing::pending = fault;
    take(listener.start(loopback, 0), "TCP start during discovery failure");
    if (fault == Fault::Registration) {
        check_disabled(listener, ErrorCode::InvalidArgument, ErrorOperation::RegisterSocket);
    } else {
        check_disabled(listener, ErrorCode::Closed, ErrorOperation::SetSocketOption);
    }

    Transport peer;
    take(peer.start(loopback, 0), "start manual peer");
    const auto outgoing = take(peer.connect({loopback, listener.port()}), "manual TCP connect");
    require(next(peer, Kind::Connected).connection == outgoing, "connect completion");
    const auto incoming = next(listener, Kind::Connected).connection;
    exchange_frame(peer, outgoing, listener, incoming);
    exchange_frame(listener, incoming, peer, outgoing);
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
    const auto end = Clock::now() + wait_budget;
    while (Clock::now() < end) {
        for (const auto& event : take(app.poll(short_poll), "receive retry")) {
            if (event.kind == Kind::Announcement && event.bytes == beacon && event.source.ip == loopback) {
                return;
            }
        }
    }

    throw std::runtime_error("missing announcement after retry");
}

void receive_failure() {
    Transport app;
    Transport peer;
    take(app.start(loopback, 0), "start receiver");
    take(peer.start(loopback, 0), "start peer");
    const auto outgoing = take(app.connect({loopback, peer.port()}), "connect before failure");
    require(next(app, Kind::Connected).connection == outgoing, "connect completion");
    const auto incoming = next(peer, Kind::Connected).connection;
    retry_send(app);

    take(peer.announce(Bytes{std::byte{0x42}}), "trigger receive");
    const auto before = native_resource_count();
    testing::pending = Fault::Receive;
    const auto end = Clock::now() + wait_budget;
    while (app.discovering() && Clock::now() < end) {
        take(app.poll(short_poll), "poll during receiver failure");
    }

    check_disabled(app, ErrorCode::Closed, ErrorOperation::ReceiveSocket);
    constexpr std::size_t discovery_sockets = 2;
    require(native_resource_count() + discovery_sockets <= before,
            "discovery pair not released before TCP shutdown");
    exchange_frame(app, outgoing, peer, incoming);
    exchange_frame(peer, incoming, app, outgoing);
    check_disabled(app, ErrorCode::Closed, ErrorOperation::ReceiveSocket);
}

std::uint16_t available_port() {
    auto probe = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "port probe");
    take(probe.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}), "bind port probe");
    return std::get<osal::IpEndpoint>(take(probe.local_address(), "assigned TCP port")).port;
}

void service_retry() {
    // No central process is needed for discovery. Fail demand scans immediately
    // so this test only waits for the service's own announcement schedule.
    namespace bus = vinc::message_bus;
    bus::detail::ControlTransport control;
    control.close = [] {};
    control.send = [](vinc::control::Frame) -> vinc::Result<void> {
        return std::unexpected(vinc::Error{bus::ErrorCode::Closed, bus::ErrorOperation::Submit});
    };
    auto client = take(bus::detail::RuntimeAccess::create(std::move(control)), "test client");
    Transport observer;
    take(observer.start(loopback, 0), "start observer");
    const auto port = available_port();
    Service service;
    take(service.start(*client, {"--name", "retry", "--vid", "42", "--interface", loopback,
                                "--port", std::to_string(port)}, nullptr), "start service");
    testing::pending = Fault::Send;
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
                std::cout << "PASS: next service announcement recovered after one send failure\n";
                return;
            }
        }
    }

    throw std::runtime_error("service did not retry its announcement");
}
}

int main() {
    try {
        service_retry();
        receive_failure();
        const auto before = native_resource_count();
        constexpr unsigned rounds = 10;
        for (unsigned i = 0; i < rounds; ++i) {
            setup_failure(Fault::Receiver);
            setup_failure(Fault::Sender);
            setup_failure(Fault::Registration);
            receive_failure();
        }

        const auto after = native_resource_count();
        require(after <= before, "resource leak across failed discovery lifetimes");
        std::cout << "PASS: RX/TX setup and registration rollback, retry, RX retirement and TCP continuity"
                  << " rounds=" << rounds << " resources before=" << before << " after=" << after << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
