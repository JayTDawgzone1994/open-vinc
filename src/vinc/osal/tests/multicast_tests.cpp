// Real multicast I/O and native resource accounting. Internal setup failures
// are driven independently by multicast_failure_tests.cpp.
#include <vinc/osal/multicast_socket.hpp>
#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#endif

namespace {
using namespace vinc::osal;
using namespace std::chrono_literals;
constexpr auto group = IPv4Address{{239, 255, 79, 11}};
constexpr auto other_group = IPv4Address{{239, 255, 79, 12}};
constexpr auto loopback = IPv4Address::loopback();
constexpr MulticastOptions shared{loopback, 1, true};
constexpr auto receive_budget = 3s;
constexpr auto retry_interval = 1ms;
constexpr int resource_rounds = 20;

static_assert(!std::is_copy_constructible_v<MulticastSocket>);
static_assert(std::is_nothrow_move_constructible_v<MulticastSocket>);
static_assert(std::is_nothrow_move_assignable_v<MulticastSocket>);

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class T>
T take(vinc::Result<T> result, const char* stage) {
    if (!result) {
        throw std::runtime_error(std::string(stage) + ": " + vinc::error_to_string(result.error()));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

Socket datagram() {
    return take(Socket::open(AddressFamily::IPv4, SocketType::Datagram), "open UDP probe");
}

std::uint16_t available_port() {
    auto probe = datagram();
    take(probe.bind_multicast(group, 0, loopback), "bind ephemeral port");
    return std::get<IpEndpoint>(take(probe.local_address(), "query port")).port;
}

void invalid(IPv4Address address, std::uint16_t port, MulticastOptions options) {
    auto result = MulticastSocket::open(address, port, options);
    require(!result && result.error().is(ErrorCode::InvalidArgument) &&
            result.error().is_operation(ErrorOperation::CreateSocket) && result.error().causes().empty(),
            "invalid parameters should fail before acquiring resources");
}

void default_interface(std::uint16_t port) {
    // A loopback-only host may have no default multicast route. Compare the
    // native membership result without sending any traffic on that route.
    auto probe = datagram();
    take(probe.bind_multicast(group, port), "bind default interface");
    const auto membership = probe.join_multicast(group);
    take(probe.close(), "close membership probe");

    auto automatic = MulticastSocket::open(group, port);
    if (!membership) {
        require(!automatic && automatic.error().is_operation(ErrorOperation::CreateSocket) &&
                automatic.error().causes().size() == 1 &&
                automatic.error().causes().front() == membership.error().record(),
                "default interface failure differs from native membership");
        std::cout << "Default membership unavailable: " << vinc::error_to_string(membership.error()) << '\n';
        return;
    }

    auto endpoint = take(std::move(automatic), "default interface");
    take(endpoint.close(), "release default membership");
}

void validate_options() {
    const auto port = available_port();
    invalid(loopback, port, shared);
    invalid(IPv4Address{{240, 0, 0, 1}}, port, shared);
    invalid(group, 0, shared);
    invalid(group, port, {group});
    invalid(group, port, {IPv4Address{{0, 0, 0, 1}}});
    invalid(group, port, {loopback, -1});
    invalid(group, port, {loopback, 256});

    default_interface(port);
    for (int hops : {0, 255}) {
        auto endpoint = take(MulticastSocket::open(group, port, {loopback, hops}), "TTL boundary");
        require(static_cast<bool>(endpoint), "TTL endpoint closed");
    }
}

void failed_open(std::uint16_t port) {
    // TEST-NET-1 is not assigned to an interface on the test hosts.
    constexpr IPv4Address unavailable{{192, 0, 2, 123}};
    auto result = MulticastSocket::open(group, port, {unavailable});
    require(!result && result.error().is_operation(ErrorOperation::CreateSocket),
            "invalid local address fell back to the default route");
    const auto& error = result.error();
    require(error.native && error.causes().size() == 1 &&
            error.causes().front().native == error.native && error.causes().front().code == error.code,
            "missing native setup error");
}

DatagramResult receive(MulticastSocket& endpoint, std::span<std::byte> data) {
    const auto deadline = std::chrono::steady_clock::now() + receive_budget;
    do {
        auto result = endpoint.try_receive_from(data);
        if (result || !result.error().is(ErrorCode::WouldBlock)) {
            return take(std::move(result), "receive multicast");
        }

        std::this_thread::sleep_for(retry_interval);
    } while (std::chrono::steady_clock::now() < deadline);

    throw std::runtime_error("timeout receiving multicast");
}

void expect_empty(MulticastSocket& endpoint) {
    std::array<std::byte, 1> data{};
    auto result = endpoint.try_receive_from(data);
    require(!result && result.error().is(ErrorCode::WouldBlock), "unexpected datagram or receive error");
}

void exchange() {
    const auto port = available_port();
    std::array members{
        take(MulticastSocket::open(group, port, shared), "first listener"),
        take(MulticastSocket::open(group, port, shared), "second listener"),
        take(MulticastSocket::open(group, port, shared), "third listener")
    };
    auto unrelated = take(MulticastSocket::open(other_group, port, shared), "other group");
    std::array<std::byte, 1> buffer{};
    for (std::size_t index = 0; index < members.size(); ++index) {
        const std::array payload{static_cast<std::byte>(index), std::byte{0x2a}};
        require(take(members[index].try_send(payload), "send") == payload.size(), "partial send");
        require(take(members[index].try_send({}), "send empty") == 0, "empty send count");
        for (auto& member : members) {
            const auto truncated = receive(member, buffer);
            const auto& source = std::get<IpEndpoint>(truncated.sender);
            require(std::get<IPv4Address>(source.address) == loopback && source.port != 0,
                    "sender must identify the selected interface");
            require(truncated.data.truncated && truncated.data.bytes == 1 && buffer[0] == payload[0],
                    "truncation must preserve the prefix");
            const auto empty = receive(member, buffer);
            require(!empty.data.truncated && empty.data.bytes == 0 && !empty.data.eof,
                    "empty datagram confused with EOF");
            expect_empty(member);
        }
        expect_empty(unrelated);
    }
}

std::size_t resources() {
#if defined(_WIN32)
    DWORD count = 0;
    require(GetProcessHandleCount(GetCurrentProcess(), &count) != FALSE, "query handles");
    return count;
#else
#if defined(__APPLE__)
    constexpr auto path = "/dev/fd";
#else
    constexpr auto path = "/proc/self/fd";
#endif
    using Iterator = std::filesystem::directory_iterator;
    const auto count = std::distance(Iterator(path), Iterator{});
    require(count > 0, "query descriptors");
    return static_cast<std::size_t>(count - 1);
#endif
}

void resource_lifetime() {
    const auto port = available_port();
    failed_open(port);
    const auto before = resources();
    {
        auto held = datagram();
        require(resources() > before, "resource counter missed a retained socket");
    }

    for (int round = 0; round < resource_rounds; ++round) {
        failed_open(port);
        auto endpoint = take(MulticastSocket::open(group, port, shared), "reuse after error");
        if (round % 2 == 0) {
            take(endpoint.close(), "close");
            take(endpoint.close(), "repeat close");
            auto sent = endpoint.try_send({});
            auto received = endpoint.try_receive_from({});
            require(!endpoint && !sent && sent.error().is(ErrorCode::Closed) &&
                    !received && received.error().is(ErrorCode::Closed), "closed endpoint still usable");
        }
    }

    const auto after = resources();
    std::cout << "native resources before=" << before << " after=" << after << '\n';
    require(after <= before, "leaked multicast resources");
}

#if defined(_WIN32)
void close_last_owner() {
    auto endpoint = take(MulticastSocket::open(group, available_port(), shared), "sole Winsock owner");
    take(endpoint.close(), "close last owner");
    // Keep the closed object alive. Going through OSAL would restart Winsock.
    const auto probe = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (probe != INVALID_SOCKET) {
        ::closesocket(probe);
        throw std::runtime_error("closed multicast endpoint retained Winsock");
    }

    require(WSAGetLastError() == WSANOTINITIALISED, "unexpected Winsock status after close");
}
#endif
} // namespace

int main() {
    try {
        // Do not include startup and teardown of the shared Winsock runtime in the samples.
        {
            const auto runtime = datagram();
            validate_options();
            exchange();
            resource_lifetime();
        }
#if defined(_WIN32)
        close_last_owner();
#endif
        std::cout << "PASS: multicast options, common port, group isolation, truncation, rollback\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
