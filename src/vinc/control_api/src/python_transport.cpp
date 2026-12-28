// Private C ABI for the bundled Python controller when socket.AF_UNIX is
// missing. No Python headers, Host runtime, C++ objects or memory ownership
// cross this boundary. close runs only after both directions have stopped.
#include <vinc/osal/socket.hpp>
#include <chrono>
#include <cstdint>
#include <limits>
#include <span>

namespace {
using Socket = vinc::osal::Socket;
using Clock = std::chrono::steady_clock;
constexpr int failed = -1;
constexpr int timed_out = -2;

int io_error(const vinc::Error& error) {
    return error.is(vinc::osal::ErrorCode::Timeout) ? timed_out : failed;
}
}

// Even allocation failures must not unwind through a caller's ctypes frame.
extern "C" __declspec(dllexport) void* vinc_control_connect(const char* path, std::uint32_t timeout_ms) noexcept {
    if (!path || !*path) {
        return nullptr;
    }

    try {
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        auto socket = Socket::open(vinc::osal::AddressFamily::Local, vinc::osal::SocketType::Stream);
        if (!socket) {
            return nullptr;
        }

        auto connected = socket->connect_until(vinc::osal::LocalEndpoint{path}, deadline);
        if (!connected) {
            return nullptr;
        }

        return new Socket(std::move(*socket));
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) int vinc_control_send(void* handle, const void* data, std::uint32_t size,
                                                      std::uint32_t timeout_ms) noexcept {
    if (!handle || !data || size > (std::numeric_limits<int>::max)()) {
        return failed;
    }

    try {
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        std::span pending(static_cast<const std::byte*>(data), size);
        while (!pending.empty()) {
            auto sent = static_cast<Socket*>(handle)->send_until(pending, deadline);
            if (!sent) {
                return io_error(sent.error());
            }
            if (*sent == 0) {
                return failed;
            }

            pending = pending.subspan(*sent);
        }

        return static_cast<int>(size);
    } catch (...) {
        return failed;
    }
}

extern "C" __declspec(dllexport) int vinc_control_recv(void* handle, void* data, std::uint32_t size,
                                                      std::uint32_t timeout_ms) noexcept {
    if (!handle || !data || !size || size > (std::numeric_limits<int>::max)()) {
        return failed;
    }

    try {
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        auto received = static_cast<Socket*>(handle)->receive_until(
            std::span(static_cast<std::byte*>(data), size), deadline);
        if (!received) {
            return io_error(received.error());
        }

        return static_cast<int>(received->bytes);
    } catch (...) {
        return failed;
    }
}

extern "C" __declspec(dllexport) void vinc_control_close(void* handle) noexcept {
    delete static_cast<Socket*>(handle);
}
