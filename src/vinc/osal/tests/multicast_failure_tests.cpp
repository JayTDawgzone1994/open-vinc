// This executable links the production multicast implementation against only
// the Socket operations it uses. No hooks are compiled into vinc::osal.
#include <vinc/osal/multicast_socket.hpp>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace vinc;
using namespace vinc::osal;

constexpr IPv4Address group{{239, 255, 90, 7}};
constexpr std::uint16_t port = 31211;
constexpr MulticastOptions options{IPv4Address::loopback(), 8, true};
constexpr NativeError diagnosis{NativeErrorSource::LinuxErrno, 24};

struct Probe {
    int step = 0;
    int fail_at = 0;
    int acquired = 0;
    int closed = 0;
    int live = 0;
    bool shared = false;
    bool isolated = false;
    bool bound = false;
    bool joined = false;
    bool routed = false;
    bool loop = false;
    bool ttl = false;
    ErrorOperation failed_operation = ErrorOperation::Unspecified;
};

Probe probe;
#if defined(_WIN32)
constexpr int sender_number = 1;
#else
constexpr int sender_number = 2;
#endif

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

Result<void> attempt(ErrorOperation operation) {
    ++probe.step;
    if (probe.step == probe.fail_at) {
        probe.failed_operation = operation;
        return std::unexpected(Error{ErrorCode::ResourceExhausted, operation, diagnosis});
    }

    return {};
}
} // namespace

namespace vinc::osal {
struct detail::SocketState {
    const int number = ++probe.acquired;

    SocketState() {
        ++probe.live;
    }

    ~SocketState() {
        --probe.live;
    }
};

Socket::Socket(std::shared_ptr<detail::SocketState> state) : state_(std::move(state)) {
}
Socket::Socket(Socket&&) noexcept = default;
Socket& Socket::operator=(Socket&&) noexcept = default;
Socket::~Socket() = default;
Socket::operator bool() const noexcept {
    return static_cast<bool>(state_);
}

Result<Socket> Socket::open(AddressFamily family, SocketType type) {
    require(family == AddressFamily::IPv4 && type == SocketType::Datagram, "wrong socket type");
    auto opened = attempt(ErrorOperation::CreateSocket);
    if (!opened) {
        return std::unexpected(opened.error());
    }

    return Socket(std::make_shared<detail::SocketState>());
}

Result<void> Socket::bind_multicast(IPv4Address address, std::uint16_t number, IPv4Address local) {
    require(state_->number == 1 && probe.shared, "bind before port sharing");
    probe.bound = true;
    require(address == group && number == port && local == options.interface_address, "wrong bind");
    return attempt(ErrorOperation::BindSocket);
}

Result<void> Socket::join_multicast(IPv4Address address, IPv4Address local) {
    require(state_->number == 1 && probe.bound, "join without a bound receiver");
    probe.joined = true;
    require(address == group && local == options.interface_address, "wrong membership");
    return attempt(ErrorOperation::SetSocketOption);
}

Result<void> Socket::set_multicast_interface(IPv4Address local) {
    require(state_->number == sender_number, "outbound interface applied to wrong socket");
    probe.routed = true;
    require(local == options.interface_address, "wrong outbound interface");
    return attempt(ErrorOperation::SetSocketOption);
}

Result<void> Socket::set_option_value(detail::SocketOptionKey key, int value) {
    using Key = detail::SocketOptionKey;
    switch (key) {
    case Key::MulticastHops:
        require(state_->number == sender_number && value == options.hops, "wrong TTL");
        probe.ttl = true;
        break;
    case Key::MulticastLoop:
        require(state_->number == sender_number && value == 1, "wrong loopback option");
        probe.loop = true;
        break;
    case Key::SharedDatagramPort:
        require(state_->number == 1 && value == 1 && !probe.bound, "wrong port sharing");
        probe.shared = true;
        break;
    case Key::MulticastAll:
        require(state_->number == 1 && value == 0, "wrong group isolation option");
        probe.isolated = true;
        break;
    default:
        throw std::runtime_error("unexpected multicast option");
    }
    return attempt(ErrorOperation::SetSocketOption);
}

Result<void> Socket::close() {
    if (!state_) {
        return {};
    }

    ++probe.closed;
    state_.reset();
    return attempt(ErrorOperation::CloseSocket);
}

Result<std::size_t> Socket::try_send_to(std::span<const std::byte>, const SocketAddress&) {
    throw std::runtime_error("unexpected send during setup");
}

Result<DatagramResult> Socket::try_receive_from(std::span<std::byte>) {
    throw std::runtime_error("unexpected receive during setup");
}
} // namespace vinc::osal

namespace {
int setup_steps() {
    auto endpoint = MulticastSocket::open(group, port, options);
    require(endpoint.has_value(), "successful setup");
    require(probe.joined && probe.routed && probe.loop && probe.ttl, "incomplete multicast setup");
#if defined(__linux__)
    require(probe.isolated, "Linux global memberships were not disabled");
#endif
    constexpr int expected_sockets = sender_number;
    require(probe.live == expected_sockets, "wrong number of acquired sockets");
    const int steps = probe.step;
    probe.fail_at = steps + 1;
    auto result = endpoint->close();
    require(!result && result.error().is_operation(ErrorOperation::CloseSocket), "lost first close error");
    require(!*endpoint && !probe.live && probe.closed == expected_sockets, "close skipped a socket");
    require(endpoint->close().has_value() && probe.closed == expected_sockets, "close retried old handle");
    return steps;
}

void fail_step(int index) {
    probe = {};
    probe.fail_at = index;
    auto endpoint = MulticastSocket::open(group, port, options);
    require(!endpoint && probe.step == index && probe.live == 0, "failure leaked or continued setup");
    const auto& error = endpoint.error();
    require(error.is_operation(ErrorOperation::CreateSocket) &&
            error.is(ErrorCode::ResourceExhausted) && error.native == diagnosis, "lost outer error");
    if (probe.failed_operation == ErrorOperation::CreateSocket) {
        require(error.causes().empty(), "duplicated CreateSocket");
        return;
    }

    const Error cause{ErrorCode::ResourceExhausted, probe.failed_operation, diagnosis};
    require(error.causes().size() == 1 && error.causes().front() == cause.record(), "lost native cause");
}
} // namespace

int main() {
    try {
        const int count = setup_steps();
        for (int step = 1; step <= count; ++step) {
            fail_step(step);
        }

        std::cout << "PASS: " << count << " acquisition failures and close rollback\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
