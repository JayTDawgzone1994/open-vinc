#pragma once

#include "transport.hpp"

#include <vinc/config.hpp>
#include <vinc/osal/socket.hpp>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <utility>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#endif

namespace {
using namespace std::chrono_literals;
using namespace vinc::network;
namespace osal = vinc::osal;
using Clock = std::chrono::steady_clock;
using Kind = Event::Kind;
using Bytes = std::vector<std::byte>;
constexpr auto wait_budget = 3s;
constexpr auto short_poll = 20ms;
constexpr auto loopback = "127.0.0.1";

void require(bool ok, const char* message) {
    if (!ok) {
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

Event next(Transport& transport, Kind expected, std::chrono::milliseconds budget = wait_budget,
           std::chrono::milliseconds interval = short_poll) {
    const auto deadline = Clock::now() + budget;
    while (Clock::now() < deadline) {
        auto events = take(transport.poll(interval), "poll");
        std::optional<Event> found;
        for (auto& event : events) {
            if (event.kind == Kind::Announcement) {
                continue;
            }
            if (event.kind != expected) {
                throw std::runtime_error("unexpected event " + std::to_string(static_cast<int>(event.kind)) +
                                         (event.error ? " " + vinc::error_to_string(*event.error) : ""));
            }

            require(!found, "unexpected duplicate connection event");
            found = std::move(event);
        }
        if (found) {
            return std::move(*found);
        }
    }
    throw std::runtime_error("timeout waiting for event " + std::to_string(static_cast<int>(expected)));
}

#if defined(_WIN32)
[[nodiscard]] osal::Socket open_unbound_socket() {
    return take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Datagram),
                "open unbound socket for resource checks");
}

void require_winsock_stopped() {
    // Opening through OSAL would start Winsock again and hide an unbalanced startup.
    const auto probe = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (probe != INVALID_SOCKET) {
        ::closesocket(probe);
        throw std::runtime_error("Winsock still active after the last owner was destroyed");
    }

    require(WSAGetLastError() == WSANOTINITIALISED, "unexpected Winsock shutdown probe error");
}
#endif

void run_with_stable_socket_runtime(void (*exercise)()) {
#if defined(_WIN32)
    // The poller's connect event can briefly outlive the last Winsock owner.
    // Keep that shutdown outside both samples, then check it separately.
    {
        const auto lifetime = open_unbound_socket();
        exercise();
    }

    require_winsock_stopped();
#else
    exercise();
#endif
}

std::size_t native_resource_count() {
#if defined(_WIN32)
    DWORD handles = 0;
    require(GetProcessHandleCount(GetCurrentProcess(), &handles) != FALSE, "count process handles");
    return handles;
#else
#if defined(__APPLE__)
    constexpr auto directory = "/dev/fd";
#else
    constexpr auto directory = "/proc/self/fd";
#endif
    using Iterator = std::filesystem::directory_iterator;
    const auto count = std::distance(Iterator(directory), Iterator{});
    require(count > 0, "count process descriptors");
    // Enumeration opens one descriptor of its own.
    return static_cast<std::size_t>(count - 1);
#endif
}
}
