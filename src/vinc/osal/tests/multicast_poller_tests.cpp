// Exercise the production poller with real loopback multicast datagrams.
#include <vinc/osal/multicast_socket.hpp>
#include <vinc/osal/socket_poller.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#if !defined(_WIN32)
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
using namespace vinc::osal;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr auto operation_timeout = 3s;
constexpr auto idle_probe = 15ms;
constexpr auto cancel_delay = 20ms;
constexpr std::size_t single_watch = 1;
constexpr std::size_t two_watches = 2;
constexpr int reopen_count = 12;
constexpr IPv4Address group{{239, 255, 42, 89}};
constexpr auto loopback = IPv4Address::loopback();
constexpr std::uint64_t receiver_tag = 0x123456789abcdef0ULL;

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

template <class T>
void expect(const vinc::Result<T>& result, ErrorCode code, const char* stage,
            ErrorOperation operation = ErrorOperation::RegisterSocket) {
    require(!result, stage);
    const auto& error = result.error();
    if (!error.is(code) || !error.is_operation(operation) || !error.causes().empty()) {
        throw std::runtime_error(std::string(stage) + ": " + vinc::error_to_string(error));
    }
}

std::uint16_t ephemeral_port() {
    auto probe = take(Socket::open(AddressFamily::IPv4, SocketType::Datagram), "open port probe");
    take(probe.bind_multicast(group, 0, loopback), "bind ephemeral port");
    return std::get<IpEndpoint>(take(probe.local_address(), "query ephemeral port")).port;
}

MulticastSocket open_endpoint(std::uint16_t port = ephemeral_port()) {
    MulticastOptions options;
    options.interface_address = loopback;
    return take(MulticastSocket::open(group, port, options), "open loopback multicast");
}

void send_marker(MulticastSocket& endpoint, std::byte marker) {
    const std::array payload{marker};
    require(take(endpoint.try_send(payload), "send marker") == payload.size(), "partial datagram");
}

void receive_marker(MulticastSocket& endpoint, std::byte marker) {
    std::array<std::byte, 1> buffer{};
    const auto received = take(endpoint.try_receive_from(buffer), "receive marker");
    require(received.data.bytes == buffer.size() && !received.data.truncated && buffer.front() == marker,
            "unexpected datagram");
}

void expect_readable(SocketPoller& poller, SocketRegistration id, std::uint64_t tag,
                     vinc::Deadline deadline = Clock::now() + operation_timeout) {
    std::array<SocketReadyEvent, 1> events{};
    const auto count = take(poller.wait_until(events, deadline), "wait for multicast");
    const auto& event = events.front();
    require(count == 1 && event.registration == id && event.user_tag == tag, "wrong watch or tag");
    require(has_event(event.events, SocketEvents::Readable) &&
                !has_event(event.events, SocketEvents::Writable),
            "multicast must report readable without writable");
}

void expect_idle(SocketPoller& poller) {
    std::array<SocketReadyEvent, 1> events{};
    expect(poller.wait_until(events, Clock::now() + idle_probe), ErrorCode::Timeout,
           "unexpected event on idle poller", ErrorOperation::WaitSocket);
}

void interests_and_waits() {
    constexpr std::array invalid{
        SocketEvents::None,
        SocketEvents::Writable,
        SocketEvents::Readable | SocketEvents::Writable,
        SocketEvents::Error,
        SocketEvents::Hangup,
        SocketEvents::Readable | SocketEvents::Error,
        SocketEvents::Readable | SocketEvents::Hangup,
        SocketEvents::Readable | static_cast<SocketEvents>(0x80)
    };
    auto receiver = open_endpoint();
    auto extra = open_endpoint();
    auto poller = take(SocketPoller::create(single_watch), "create single-watch poller");
    for (const auto interests : invalid) {
        expect(poller.add(receiver, interests), ErrorCode::InvalidArgument, "invalid multicast add");
    }

    const auto id = take(poller.add(receiver, SocketEvents::Readable, receiver_tag), "register multicast");
    expect(poller.add(receiver, SocketEvents::Readable), ErrorCode::Busy, "duplicate multicast watch");
    expect(poller.add(extra, SocketEvents::Readable), ErrorCode::ResourceExhausted, "full poller");
    take(poller.modify(id, SocketEvents::Readable), "retain readable");
    for (const auto interests : invalid) {
        expect(poller.modify(id, interests), ErrorCode::InvalidArgument, "invalid multicast modify");
    }

    expect_idle(poller);
    std::array<SocketReadyEvent, 1> events{};
    std::stop_source stop;
    std::jthread cancel([&] {
        std::this_thread::sleep_for(cancel_delay);
        stop.request_stop();
    });
    expect(poller.wait_until(events, Clock::now() + operation_timeout, stop.get_token()),
           ErrorCode::Cancelled, "cancel multicast wait", ErrorOperation::WaitSocket);
    cancel.join();

    take(poller.wake(), "wake multicast poller");
    const auto count = take(poller.wait_until(events, Clock::now() + operation_timeout), "consume wake");
    require(count == 0, "wake delivered a socket event");
    expect_idle(poller);

    // Rejected modifications and cancellation must leave the original interest active.
    constexpr std::byte marker{0x42};
    send_marker(receiver, marker);
    expect_readable(poller, id, receiver_tag);
    expect_readable(poller, id, receiver_tag, Clock::now());
    receive_marker(receiver, marker);
    expect_idle(poller);
    take(poller.remove(id), "remove multicast");
}

void ordinary_writable() {
    auto endpoint = open_endpoint();
    auto ordinary = take(Socket::open(AddressFamily::IPv4, SocketType::Datagram), "open ordinary UDP");
    take(ordinary.bind(IpEndpoint{loopback, 0}), "bind ordinary UDP");
    auto poller = take(SocketPoller::create(two_watches), "create mixed poller");
    const auto multicast = take(poller.add(endpoint, SocketEvents::Readable), "watch multicast");
    const auto udp = take(poller.add(ordinary, SocketEvents::Readable), "watch ordinary UDP");
    take(poller.modify(udp, SocketEvents::Writable), "enable ordinary UDP writes");
    expect(poller.modify(multicast, SocketEvents::Writable), ErrorCode::InvalidArgument,
           "enabled multicast writes in mixed poller");

    std::array<SocketReadyEvent, 1> events{};
    const auto count = take(poller.wait_until(events, Clock::now() + operation_timeout), "wait for UDP");
    require(count == 1 && events.front().registration == udp &&
                has_event(events.front().events, SocketEvents::Writable),
            "ordinary UDP must remain writable");
    take(poller.remove(udp), "remove ordinary UDP");
    expect_idle(poller);
    take(poller.remove(multicast), "remove multicast");
}

void move_and_remove() {
    auto source = open_endpoint();
    auto destination = open_endpoint();
    {
        auto poller = take(SocketPoller::create(two_watches), "create move poller");
        const auto id = take(poller.add(source, SocketEvents::Readable, receiver_tag), "watch source");
        const auto replaced = take(poller.add(destination, SocketEvents::Readable), "watch destination");
        auto moved = std::move(source);
        require(!source && moved, "move construction lost endpoint");
        expect(poller.add(source, SocketEvents::Readable), ErrorCode::InvalidArgument, "watch moved-from");
        expect(poller.add(moved, SocketEvents::Readable), ErrorCode::Busy, "watch duplicated after move");
        send_marker(moved, std::byte{1});
        expect_readable(poller, id, receiver_tag);
        receive_marker(moved, std::byte{1});

        destination = std::move(moved);
        require(!moved && destination, "move assignment lost endpoint");
        expect(poller.remove(replaced), ErrorCode::NotFound, "overwritten watch still active");
        send_marker(destination, std::byte{2});
        expect_readable(poller, id, receiver_tag);
        receive_marker(destination, std::byte{2});

        take(poller.remove(id), "remove moved endpoint");
        send_marker(destination, std::byte{3});
        expect_idle(poller);
        const auto renewed = take(poller.add(destination, SocketEvents::Readable), "watch again");
        require(renewed != id, "reused registration after removal");
        expect_readable(poller, renewed, 0);
        receive_marker(destination, std::byte{3});
    }

    // Destroying a poller with a live watch must leave both directions usable.
    send_marker(destination, std::byte{4});
    auto next = take(SocketPoller::create(single_watch), "create replacement poller");
    const auto id = take(next.add(destination, SocketEvents::Readable), "watch after poller destruction");
    expect_readable(next, id, 0);
    receive_marker(destination, std::byte{4});
    take(next.remove(id), "remove replacement watch");
}

#if !defined(_WIN32)
int first_free_descriptor() {
    const auto limit = ::sysconf(_SC_OPEN_MAX);
    for (int fd = STDERR_FILENO + 1; fd < limit; ++fd) {
        if (::fcntl(fd, F_GETFD) == -1) {
            require(errno == EBADF, "probe free descriptor");
            return fd;
        }
    }

    throw std::runtime_error("no free descriptor for multicast test");
}

void require_receiver_descriptor(int fd, std::uint16_t port) {
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    // The receiver is IPv4. getsockname writes at most size bytes into this live sockaddr_in.
    const auto result = ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size);
    require(result == 0 && size == sizeof(address) && address.sin_family == AF_INET &&
                ntohs(address.sin_port) == port,
            "receiver did not reuse the expected descriptor");
}
#endif

void close_before_remove() {
    auto poller = take(SocketPoller::create(single_watch), "create reuse poller");
    const auto port = ephemeral_port();
#if !defined(_WIN32)
    // The single-threaded fixture opens the receiver first. Do not assume fd 3 is available.
    const int fd = first_free_descriptor();
#endif
    auto endpoint = open_endpoint(port);
#if !defined(_WIN32)
    require_receiver_descriptor(fd, port);
#endif
    auto tag = receiver_tag;
    auto id = take(poller.add(endpoint, SocketEvents::Readable, tag), "initial watch");
    for (int round = 0; round < reopen_count; ++round) {
        // Leave data pending under the old ID, then reopen before the poller can prune it.
        send_marker(endpoint, std::byte{0xff});
        expect_readable(poller, id, tag);
        take(endpoint.close(), "close watched endpoint");
#if !defined(_WIN32)
        require(::fcntl(fd, F_GETFD) == -1 && errno == EBADF, "watch kept receiver descriptor open");
#endif
        auto reopened = open_endpoint(port);
#if !defined(_WIN32)
        require_receiver_descriptor(fd, port);
#endif
        const auto marker = static_cast<std::byte>(round);
        send_marker(reopened, marker);
        if (round % 2 == 0) {
            // Exercise both wait-first and add-first cleanup of the stale registration.
            expect_idle(poller);
        }

        ++tag;
        const auto fresh = take(poller.add(reopened, SocketEvents::Readable, tag), "reuse watch slot");
        require(fresh != id, "reused stale registration");
        expect(poller.modify(id, SocketEvents::Readable), ErrorCode::NotFound, "modified old watch");
        expect(poller.remove(id), ErrorCode::NotFound, "removed old watch");
        expect_readable(poller, fresh, tag);
        receive_marker(reopened, marker);
        endpoint = std::move(reopened);
        id = fresh;
    }

    take(poller.remove(id), "remove last watch");
}
} // namespace

int main() {
    try {
        interests_and_waits();
        ordinary_writable();
        move_and_remove();
        close_before_remove();
        std::cout << "PASS: multicast poller interests, waits, moves, removal and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
