// Manage stable watch identities above the platform readiness backend.
// Check that a watch is still live before delivering events from an OS wait batch.

#include <vinc/osal/detail/operation_error.hpp>
#include <vinc/time.hpp>
#include <vinc/osal/detail/socket_native.hpp>
#include <vinc/osal/multicast_socket.hpp>
#include <algorithm>
#include <atomic>
#include <climits>
#include <limits>
#include <new>

namespace vinc::osal::detail {
struct SocketPollerState {
    struct Entry {
        SocketRegistration registration;
        std::weak_ptr<SocketState> socket;
        SocketHandle handle;
        SocketEvents allowed;
        std::uint64_t tag;
    };

    std::unique_ptr<NativeSocketPoller> native;
    std::vector<Entry> entries;
    std::vector<NativeSocketEvent> events;
    std::size_t maximum;

    void prune() noexcept {
        std::erase_if(entries, [&](const Entry& entry) {
            auto socket = entry.socket.lock();
            if (socket && socket->handle == entry.handle) {
                return false;
            }
            // Closing a descriptor automatically removes POSIX kernel watches.
            // Do not delete by its old number: a new socket may reuse it.
            native->remove(invalid_socket, entry.registration.value);
            return true;
        });
    }
};
}

namespace vinc::osal {
namespace {
constexpr auto socket_interests = SocketEvents::Readable | SocketEvents::Writable;
// Keep room for the native wake descriptor when converting the poll count.
constexpr auto maximum_watches = static_cast<std::size_t>(INT_MAX - 1);

bool valid_interests(SocketEvents interests, SocketEvents allowed = socket_interests) {
    const auto unsupported = static_cast<unsigned>(interests) & ~static_cast<unsigned>(allowed);
    return interests != SocketEvents::None && unsupported == 0;
}

vinc::Result<SocketRegistration> next_registration() {
    static std::atomic<std::uint64_t> sequence{1};
    auto value = sequence.load(std::memory_order_relaxed);
    do {
        if (value == std::numeric_limits<std::uint64_t>::max()) {
            return std::unexpected(vinc::Error{vinc::osal::ErrorCode::ResourceExhausted,
                                               vinc::osal::ErrorOperation::RegisterSocket});
        }
    } while (!sequence.compare_exchange_weak(value, value + 1, std::memory_order_relaxed));
    return SocketRegistration{value};
}
}

SocketPoller::SocketPoller(std::unique_ptr<detail::SocketPollerState> state) : state_(std::move(state)) {
}

SocketPoller::~SocketPoller() = default;
SocketPoller::SocketPoller(SocketPoller&&) noexcept = default;
SocketPoller& SocketPoller::operator=(SocketPoller&&) noexcept = default;

vinc::Result<SocketPoller> SocketPoller::create(std::size_t maximum, vinc::Deadline deadline,
                                                std::stop_token token) {
    if (token.stop_requested()) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Cancelled, vinc::osal::ErrorOperation::InitializeService});
    }

    if (std::chrono::steady_clock::now() >= deadline) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Timeout, vinc::osal::ErrorOperation::InitializeService});
    }

    if (!maximum || maximum > maximum_watches) {
        return std::unexpected(vinc::Error{vinc::osal::ErrorCode::InvalidArgument,
                                           vinc::osal::ErrorOperation::InitializeService});
    }

    auto state = std::make_unique<detail::SocketPollerState>();
    state->entries.reserve(maximum);
    state->events.resize(maximum);
    state->maximum = maximum;
    auto native = detail::NativeSocketPoller::create(maximum, deadline, token);
    if (!native) {
        return std::unexpected(detail::operation_error(ErrorOperation::InitializeService, native.error()));
    }
    state->native = std::move(*native);
    return SocketPoller(std::move(state));
}

vinc::Result<SocketPoller> SocketPoller::create_growing(std::size_t event_batch, vinc::Deadline deadline,
                                                       std::stop_token token) {
    auto poller = create(event_batch, deadline, token);
    if (!poller) {
        return std::unexpected(poller.error());
    }

    auto& state = *poller->state_;
    state.maximum = std::min(maximum_watches, state.entries.max_size());
    return poller;
}

vinc::Result<SocketRegistration> SocketPoller::add(Socket& socket, SocketEvents interests,
                                                   std::uint64_t tag) {
    return add_socket(socket, interests, tag, socket_interests);
}

vinc::Result<SocketRegistration> SocketPoller::add(MulticastSocket& socket, SocketEvents interests,
                                                   std::uint64_t tag) {
    return add_socket(socket.receiver_, interests, tag, SocketEvents::Readable);
}

vinc::Result<SocketRegistration> SocketPoller::add_socket(Socket& socket, SocketEvents interests,
                                                          std::uint64_t tag, SocketEvents allowed) {
    if (!state_) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Closed, vinc::osal::ErrorOperation::RegisterSocket});
    }

    if (!socket || !valid_interests(interests, allowed)) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::InvalidArgument, vinc::osal::ErrorOperation::RegisterSocket});
    }

    state_->prune();
    for (const auto& entry : state_->entries) {
        if (entry.socket.lock() == socket.state_) {
            return std::unexpected(
                vinc::Error{vinc::osal::ErrorCode::Busy, vinc::osal::ErrorOperation::RegisterSocket});
        }
    }

    if (state_->entries.size() == state_->maximum) {
        return std::unexpected(vinc::Error{vinc::osal::ErrorCode::ResourceExhausted,
                                           vinc::osal::ErrorOperation::RegisterSocket});
    }

    auto registration = next_registration();
    if (!registration) {
        return std::unexpected(registration.error());
    }

    // Reserve before registering with the kernel. Publishing the weak entry
    // below is allocation-free, so a failed growth leaves no orphaned watch.
    try {
        if (state_->entries.size() == state_->entries.capacity()) {
            const auto next = std::min(state_->maximum, state_->entries.capacity() * 2);
            state_->entries.reserve(next);
        }

        auto added = state_->native->add(socket.state_->handle, registration->value, interests);
        if (!added) {
            return std::unexpected(added.error());
        }
    } catch (const std::bad_alloc&) {
        return std::unexpected(vinc::Error{ErrorCode::ResourceExhausted, ErrorOperation::RegisterSocket});
    }

    state_->entries.push_back({*registration, socket.state_, socket.state_->handle, allowed, tag});
    return *registration;
}

vinc::Result<void> SocketPoller::modify(SocketRegistration registration, SocketEvents interests) {
    if (!state_) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Closed, vinc::osal::ErrorOperation::RegisterSocket});
    }

    if (!valid_interests(interests)) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::InvalidArgument, vinc::osal::ErrorOperation::RegisterSocket});
    }

    state_->prune();
    for (auto it = state_->entries.begin(); it != state_->entries.end(); ++it) {
        if (it->registration == registration) {
            if (!valid_interests(interests, it->allowed)) {
                return std::unexpected(
                    vinc::Error{ErrorCode::InvalidArgument, ErrorOperation::RegisterSocket});
            }

            auto result = state_->native->modify(it->handle, registration.value, interests);
            if (!result) {
                // A backend may have changed only one direction (kqueue). A failed
                // native modify invalidates the registration, never half-updates it.
                state_->native->remove(it->handle, registration.value);
                state_->entries.erase(it);
            }

            return result;
        }
    }

    return std::unexpected(
        vinc::Error{vinc::osal::ErrorCode::NotFound, vinc::osal::ErrorOperation::RegisterSocket});
}

vinc::Result<void> SocketPoller::remove(SocketRegistration registration) {
    if (!state_) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Closed, vinc::osal::ErrorOperation::RegisterSocket});
    }
    state_->prune();
    const auto it = std::find_if(state_->entries.begin(), state_->entries.end(), [&](const auto& entry) {
        return entry.registration == registration;
    });
    if (it == state_->entries.end()) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::NotFound, vinc::osal::ErrorOperation::RegisterSocket});
    }
    state_->native->remove(it->handle, registration.value);
    state_->entries.erase(it);
    return {};
}

vinc::Result<std::size_t> SocketPoller::wait_until(std::span<SocketReadyEvent> output,
                                                   vinc::Deadline deadline, std::stop_token token) {
    if (!state_) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Closed, vinc::osal::ErrorOperation::WaitSocket});
    }

    if (output.empty()) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::InvalidArgument, vinc::osal::ErrorOperation::WaitSocket});
    }
    state_->prune();
    std::stop_callback stopped(token, [this] {
        (void)state_->native->wake();
    });
    for (;;) {
        if (token.stop_requested()) {
            return std::unexpected(
                vinc::Error{vinc::osal::ErrorCode::Cancelled, vinc::osal::ErrorOperation::WaitSocket});
        }

        const auto now = std::chrono::steady_clock::now();
        int milliseconds = -1;
        if (deadline != vinc::Deadline::max()) {
            // Clamp before subtraction to avoid duration overflow for arbitrary deadlines.
            if (deadline <= now) {
                milliseconds = 0;
            } else if (deadline - std::chrono::milliseconds(INT_MAX) > now) {
                milliseconds = INT_MAX;
            } else {
                milliseconds =
                    static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count());
            }
        }

        auto count = state_->native->wait(
            std::span(state_->events).first(std::min(output.size(), state_->events.size())), milliseconds);
        if (token.stop_requested()) {
            return std::unexpected(
                vinc::Error{vinc::osal::ErrorCode::Cancelled, vinc::osal::ErrorOperation::WaitSocket});
        }

        if (!count) {
            if (count.error().is(vinc::osal::ErrorCode::WouldBlock)) {
                continue; // interrupted native wait
            }

            if (count.error().is(vinc::osal::ErrorCode::Timeout) &&
                std::chrono::steady_clock::now() < deadline) {
                continue;
            }

            return std::unexpected(count.error());
        }

        if (*count == 0) {
            return std::size_t{0}; // explicit wake
        }

        std::size_t written = 0;
        for (std::size_t i = 0; i < *count; ++i) {
            const auto& event = state_->events[i];
            auto it = std::find_if(state_->entries.begin(), state_->entries.end(), [&](const auto& entry) {
                return entry.registration.value == event.id;
            });
            if (it == state_->entries.end()) {
                continue;
            }

            auto socket = it->socket.lock();
            if (!socket || socket->handle != it->handle) {
                continue;
            }
            output[written++] = {it->registration, event.events, it->tag};
        }

        if (written) {
            return written;
        }
    }
}

vinc::Result<void> SocketPoller::wake() noexcept {
    if (!state_) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Closed, vinc::osal::ErrorOperation::WakeSocket});
    }

    return state_->native->wake();
}
} // namespace vinc::osal
