// Only loopback traffic. Exercise the status command through the real service.
#include "service_support.hpp"
#include "protocol.hpp"
#include <thread>

namespace {
struct Fixture {
    std::shared_ptr<vinc::message_bus::Client> client = service_client();
    Service service;
    std::uint16_t port = available_port();

    Fixture() {
        take(service.start(*client, {"--name", "local", "--vid", "41", "--interface", loopback,
                                     "--port", std::to_string(port)}, nullptr), "start service");
    }

    void connect(std::uint16_t remote, const std::string& name = "target") {
        take(service.command({"connect", name, loopback, std::to_string(remote)}), "set endpoint");
    }

    std::string diagnostic() {
        constexpr std::string_view label = "last network diagnostic: ";
        const auto end = Clock::now() + vinc::config::network_io_timeout + wait_budget;
        do {
            const auto status = take(service.command({"status"}), "read status");
            const auto found = status.find(label);
            if (found != std::string::npos) {
                const auto start = found + label.size();
                const auto line = status.substr(start, status.find('\n', start) - start);
                std::cout << line << '\n';
                return line;
            }
            take(service.poll(), "advance connection");
        } while (Clock::now() < end);
        throw std::runtime_error("missing network diagnostic");
    }
};

std::uint16_t local_port(const osal::Socket& socket) {
    return std::get<osal::IpEndpoint>(take(socket.local_address(), "query local address")).port;
}

std::string outbound_prefix(std::uint16_t port) {
    return "TCP outbound peer=target remote=127.0.0.1:" + std::to_string(port) + " ";
}

void immediate_failure() {
    Fixture app;
    Transport listener;
    take(listener.start(loopback, 0), "start listener");
    // Fill admission without polling the service. The next request fails
    // synchronously, so there is no connection ID or Closed event to consult.
    for (std::size_t index = 0; index < vinc::config::network_max_connections; ++index) {
        app.connect(listener.port(), "pending-" + std::to_string(index));
        next(listener, Kind::Connected);
    }

    app.connect(listener.port());
    const auto status = take(app.service.command({"status"}), "read immediate failure");
    const vinc::Error full{osal::ErrorCode::ResourceExhausted, osal::ErrorOperation::ConnectSocket};
    require(status.contains(outbound_prefix(listener.port()) + vinc::error_to_string(full)) &&
            !status.contains("firewall"), "immediate failure lost endpoint or misreported a timeout");
}

void connect_timeout() {
    Fixture app;
    Transport first;
    take(first.start(loopback, 0), "start first listener");
    app.connect(first.port());
    // Changing the directory must not relabel a pending connection. Transport
    // checks deadlines before ready events, even for an immediately ready socket.
    app.connect(available_port());
    std::this_thread::sleep_until(Clock::now() + vinc::config::network_io_timeout);
    const auto line = app.diagnostic();
    const vinc::Error timeout{osal::ErrorCode::Timeout, osal::ErrorOperation::ConnectSocket};
    require(line.starts_with(outbound_prefix(first.port())) &&
            line.contains(vinc::error_to_string(timeout)) && line.contains("inbound firewall"),
            "connect timeout lost original endpoint, error or troubleshooting hint");
}

void refusal() {
    Fixture app;
    auto reserved = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "reserve port");
    take(reserved.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}), "bind without listening");
    const auto port = local_port(reserved);

    // Darwin may drop SYNs while a bound socket is not listening.
    take(reserved.close(), "release refusal port");

    app.connect(port);
    const auto line = app.diagnostic();
    require(line.starts_with(outbound_prefix(port)) &&
            line.contains("Connection refused") && line.contains("ConnectSocket") &&
            line.contains("[native=") && !line.contains("firewall"), "refusal misclassified or missing native error");
}

void outbound_hello_timeout() {
    Fixture app;
    Transport listener;
    take(listener.start(loopback, 0), "start silent listener");
    app.connect(listener.port());
    next(listener, Kind::Connected);
    const auto line = app.diagnostic();
    require(line.starts_with(outbound_prefix(listener.port())) &&
            line.contains("Timed out waiting for Hello") && !line.contains("firewall"),
            "established outbound stream misreported as a connect timeout");
}

void unexpected_hello() {
    Fixture app;
    Transport listener;
    take(listener.start(loopback, 0), "start other peer");
    app.connect(listener.port());
    const auto id = next(listener, Kind::Connected).connection;
    const auto hello = wire::identity(wire::Kind::Hello, {"other", 42, listener.port()});
    take(listener.send(id, hello), "send mismatched identity");
    next(listener, Kind::Sent);
    const auto line = app.diagnostic();
    require(line.starts_with(outbound_prefix(listener.port())) &&
            line.contains("unexpected Hello from other") && !line.contains("firewall"),
            "lost handshake rejection or replaced requested peer");
}

enum class ClientBehavior { HalfClose, Silent };

void inbound_failure(ClientBehavior behavior) {
    Fixture app;
    auto raw = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream), "open raw client");
    take(raw.connect_until(osal::IpEndpoint{osal::IPv4Address::loopback(), app.port},
                           Clock::now() + wait_budget), "connect raw client");
    const auto port = local_port(raw);
    if (behavior == ClientBehavior::HalfClose) {
        take(raw.shutdown(osal::ShutdownDirection::Write), "end stream before Hello");
    }

    const auto line = app.diagnostic();
    require(line.contains("TCP inbound remote=127.0.0.1:" + std::to_string(port) + " ") &&
            !line.contains("firewall") && !line.contains("ConnectSocket"), "wrong accepted connection context");
    if (behavior == ClientBehavior::Silent) {
        require(line.contains("Hello"), "silent client must time out during Hello");
    } else {
        require(line.contains("ReceiveSocket"), "missing inbound receive error");
    }
}
}

int main() {
    try {
        connect_timeout();
        immediate_failure();
        refusal();
        outbound_hello_timeout();
        unexpected_hello();
        inbound_failure(ClientBehavior::HalfClose);
        inbound_failure(ClientBehavior::Silent);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
