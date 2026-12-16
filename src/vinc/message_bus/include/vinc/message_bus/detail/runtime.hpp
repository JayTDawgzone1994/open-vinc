#pragma once

// Private bridge between module supervision, control sessions and the Message Bus.
// Application code receives Client from BaseModule instead of constructing its own transport.

#include <vinc/message_bus/message_bus.hpp>
#include <vinc/control/protocol.hpp>
#include <vinc/time.hpp>
namespace vinc::control { class Session; }
#include <functional>
#include <vinc/message_bus/detail/notifications.hpp>

namespace vinc::message_bus::detail {
struct Attachment;
constexpr std::uint16_t message_bus_domain = static_cast<std::uint16_t>(control::Domain::MessageBus);

// Host supplies ownership through these callbacks. The bus never opens a Socket,
// starts an I/O worker or becomes a second receiver of application frames.
struct ControlTransport {
    std::function<Result<void>(control::Frame)> send;
    std::function<void()> close;
    std::uint64_t generation = 0;
};

class RuntimeAccess {
public:
    static vinc::Result<std::shared_ptr<Client>> create(std::shared_ptr<control::Session>, std::uint64_t generation = 0);
    static vinc::Result<std::shared_ptr<Client>> create(ControlTransport);
    // Called only by the module's existing receive dispatcher; does not map/copy payload.
    // Already closed reports Closed/Receive; malformed input reports Protocol/Receive.
    // The owner must join its receiver before final shutdown, not suppress receive errors.
    static vinc::Result<void> receive(Client&, control::Frame);
    static void shutdown(Client&) noexcept;
    // Progress release batches and missing-source checks without waiting for a reply.
    static Result<void> progress_control(Client&);
    // Existing Host receive worker retries failed routes; it never invokes user code.
    static void progress_notifications(Client&);
    // Only the admitted coordinator calls these. A false result means
    // direct OS notification is still in effect during optional setup.
    static bool begin_parallel_scan(Client&) noexcept;
    static void end_parallel_scans(Client&);
    static NotificationDiagnostics notification_diagnostics(Client&);
    // Framework diagnostic snapshot. No mappings, payload or user callbacks.
    static std::vector<Attachment> inspect_attachments(Client&);
};
} // namespace vinc::message_bus::detail
