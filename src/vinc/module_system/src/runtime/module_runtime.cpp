#include <vinc/log/detail/transport.hpp>
#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/detail/module_locks.hpp>
#include <vinc/module/detail/module_queries.hpp>
#include <vinc/module/detail/module_params.hpp>
#include <vinc/param/detail/client_access.hpp>
#include <vinc/param/detail/protocol.hpp>
#include <vinc/module/detail/context_runtime.hpp>
// Child bootstrap and hook dispatcher. A separate watchdog receives control frames
// while application hooks run serially, so a blocked hook cannot disable parent-loss detection.

#include <vinc/time.hpp>
#include <vinc/osal/path.hpp>
#include <vinc/osal/notification.hpp>
#include <vinc/module/detail/contract_report.hpp>
#include <vinc/module/detail/runtime_services.hpp>
#include <vinc/config.hpp>
#include <vinc/module/detail/error_protocol.hpp>
#include <vinc/module/detail/notification_protocol.hpp>
#include <vinc/module/base_module.hpp>
#include <vinc/module/detail/module_runtime.hpp>
#include <vinc/control/channel.hpp>
#include <vinc/module/detail/module_protocol.hpp>
#include <vinc/message_bus/detail/runtime.hpp>
#include <atomic>
#include <bit>
#include <charconv>
#include <condition_variable>
#include <vinc/rpc/detail/host.hpp>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
#ifdef VINC_MODULE_TESTING
#include "fault_hooks.hpp"
#endif
#ifdef VINC_SHUTDOWN_TESTING
#include "shutdown_test_hooks.hpp"
#endif

namespace vinc {
class detail::ModuleMessageBusAccess {
public:
    static CommandCatalog seal_commands(detail::ModuleObject& module) {
        return module.context.commands.seal();
    }

    static void attach(detail::ModuleObject& module, std::shared_ptr<message_bus::Client> client,
                       ContextRuntime& runtime, param::detail::Access& params, log::detail::Access* logs, rpc::detail::Access& rpc) {
        module.context.client_ = std::move(client);
        module.context.runtime_ = &runtime;
        module.context.health.runtime_ = &runtime;
        param::detail::ClientAccess::bind(module.context.param, params);
        rpc::detail::ClientAccess::bind(module.context.rpc_, rpc);
        if (logs) {
            log::detail::ClientAccess::bind(module.context.log, *logs);
        }
    }

    static void quiesce(detail::ModuleObject& module) {
        // Stop admission and wake waits before entering here. The active pump owns
        // its Topic pool, so releasing this flag also proves its workers joined.
        // on_stop may then join application threads without racing user callbacks.
        std::unique_lock lock(module.context.pump_owner_mutex_);
        module.context.pump_finished_.wait(lock, [&] {
            return !module.context.pumping_.test();
        });
    }

    static void identify(detail::ModuleObject& module, MID mid) {
        module.mid_ = mid;
    }

    static void name(detail::ModuleObject& module, std::string name) {
        module.module_name_ = std::move(name);
    }
};

namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;

std::optional<std::uint64_t> parse_number(const std::string& text) {
    std::uint64_t value = 0;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return {};
    }

    return value;
}

// Per-process limits; values and child exit statuses preserve the existing bootstrap ABI.
constexpr std::size_t pending_request_limit = 32;
constexpr std::size_t central_session_limit = 2;
constexpr std::uint64_t maximum_bootstrap_timeout_ms = 86400000;
constexpr std::uint64_t maximum_stop_grace_ms = 60000;

namespace child_exit {
constexpr int invalid_bootstrap = 64;
constexpr int connection_failed = 65;
constexpr int handshake_failed = 66;
constexpr int application_exception = detail::module_application_failure_exit;
constexpr int central_lost = 72;
constexpr int stop_deadline_expired = 73;
constexpr int invalid_stop_message = 74;
constexpr int watchdog_exception = 75;
}

struct Bootstrap {
    std::uint64_t generation;
    std::uint64_t interval;
    std::uint64_t timeout;
    std::uint64_t startup;
    std::uint64_t grace;
    bool debug;
};

// Host-only endpoints. Central owns name retirement; opening never creates or
// unlinks resources. Plugins can request a Context wait but never own/access
// this native receiver; all callers share Host admission and recovery.
struct HostNotification {
    osal::NotificationReceiver receiver;
    osal::NotificationSender sender;
    std::mutex sender_mutex;
    std::mutex diagnostics_mutex;
    std::string name;
    bool active = false;
    std::stop_source stop_source;
    std::condition_variable_any fallback;
    std::mutex fallback_mutex;
    message_bus::detail::NotificationDiagnostics wait_diagnostics;
    message_bus::detail::NotificationDiagnostics send_diagnostics;
    Deadline receiver_retry{};
    Deadline sender_retry{};
    std::uint32_t consecutive_send_failures = 0;

    static void failed(message_bus::detail::NotificationDiagnostics& diagnostics, const Error& error) {
        if (!diagnostics.first_failure) {
            const auto timestamp = unix_nanoseconds();
            diagnostics.first_failure = timestamp ? *timestamp : 0;
        }
        diagnostics.degraded = true;
        ++diagnostics.failures;
        diagnostics.last_error = error;
    }

    static void recovered(message_bus::detail::NotificationDiagnostics& diagnostics) {
        if (diagnostics.degraded) {
            ++diagnostics.recoveries;
        }
        diagnostics.degraded = false;
    }

    Result<void> open(std::string_view resource) {
        auto receiving = osal::NotificationReceiver::open(resource);
        if (!receiving) {
            return std::unexpected(wrap_error(ErrorCode::NotificationFailed,
                                             ErrorOperation::PrepareNotification, receiving.error()));
        }

        auto sending = osal::NotificationSender::open(resource);
        if (!sending) {
            return std::unexpected(wrap_error(ErrorCode::NotificationFailed,
                                             ErrorOperation::PrepareNotification, sending.error()));
        }

        std::lock_guard lock(sender_mutex);
        name = resource;
        receiver = std::move(*receiving);
        sender = std::move(*sending);
        active = true;
        return {};
    }

    void wake() {
        std::lock_guard lock(sender_mutex);
        if (!active) {
            return;
        }
        const auto now = control::Clock::now();
        const bool backing_off = consecutive_send_failures >= config::notification_send_failures_before_backoff &&
                                 now < sender_retry;
        if (backing_off) {
            return;
        }
        auto sent = sender.notify();
        std::lock_guard diagnostic_lock(diagnostics_mutex);
        if (!sent) {
            failed(send_diagnostics, wrap_error(ErrorCode::NotificationFailed,
                ErrorOperation::NotifyPump, sent.error()));
            sender_retry = now + config::notification_retry_interval;
            ++consecutive_send_failures;
            return;
        }
        consecutive_send_failures = 0;
        sender_retry = {};
        recovered(send_diagnostics);
    }

    void cancel() {
        // Cancellation callbacks never acquire the inbox/sender mutex. A wait
        // owns its receiver until the callback has finished and been unregistered.
        stop_source.request_stop();
    }

    ModuleNotifications snapshot(message_bus::Client& client) {
        const auto convert = [](const message_bus::detail::NotificationDiagnostics& value) {
            return NotificationHealth{value.degraded, value.target, value.failures, value.retries,
                value.recoveries, value.first_failure, value.last_error};
        };
        ModuleNotifications result;
        {
            std::lock_guard lock(sender_mutex);
            result.observed = active;
        }
        {
            std::lock_guard lock(diagnostics_mutex);
            result.receiver = convert(wait_diagnostics);
            result.local_sender = convert(send_diagnostics);
        }
        result.publisher_routes = convert(message_bus::detail::RuntimeAccess::notification_diagnostics(client));
        return result;
    }

    void progress() {
        std::string resource;
        {
            std::lock_guard lock(sender_mutex);
            if (!active || sender_retry == Deadline{} || control::Clock::now() < sender_retry) {
                return;
            }
            resource = name;
            sender_retry = control::Clock::now() + config::notification_retry_interval;
        }
        auto opened = osal::NotificationSender::open(resource);
        {
            std::lock_guard lock(sender_mutex);
            if (!active) {
                return;
            }
            std::lock_guard diagnostic_lock(diagnostics_mutex);
            ++send_diagnostics.retries;
            if (!opened) {
                failed(send_diagnostics, wrap_error(ErrorCode::NotificationFailed,
                    ErrorOperation::PrepareNotification, opened.error()));
                return;
            }
            sender = std::move(*opened);
            sender_retry = {};
        }
        wake();
    }

    void wait(Deadline requested_deadline = Deadline::max()) {
        const auto now = control::Clock::now();
        const auto deadline = (std::min)(requested_deadline, now + config::module_pump_idle_interval);
        if (deadline <= now || stop_source.stop_requested()) {
            return;
        }

        bool degraded;
        {
            std::lock_guard lock(diagnostics_mutex);
            degraded = wait_diagnostics.degraded;
        }
        if (degraded && now >= receiver_retry && !stop_source.stop_requested()) {
            // Only the pump thread replaces the receiver, between completed waits.
            // Reopening never creates/unlinks or changes the generation's name.
            auto opened = osal::NotificationReceiver::open(name);
            std::lock_guard lock(diagnostics_mutex);
            ++wait_diagnostics.retries;
            receiver_retry = now + config::notification_retry_interval;
            if (opened) {
                receiver = std::move(*opened);
                degraded = false;
            } else {
                failed(wait_diagnostics, wrap_error(ErrorCode::NotificationFailed,
                    ErrorOperation::PrepareNotification, opened.error()));
            }
        }
        if (!degraded) {
#ifdef VINC_MODULE_TESTING
            module_system::test::checkpoint(module_system::test::Point::NotificationWait);
#endif
            auto waited = receiver.wait_until(deadline, stop_source.get_token());
#ifdef VINC_MODULE_TESTING
            std::string_view outcome = "failure";
            if (waited) {
                outcome = "notified";
            } else if (waited.error().is(osal::ErrorCode::Timeout)) {
                outcome = "timeout";
            }
            module_system::test::checkpoint(module_system::test::Point::NotificationWaitFinished, nullptr, outcome);
#endif
            std::lock_guard lock(diagnostics_mutex);
            if (waited || waited.error().is(osal::ErrorCode::Timeout)) {
                recovered(wait_diagnostics);
                return;
            }
            if (waited.error().is(osal::ErrorCode::Cancelled)) {
                return;
            }
            failed(wait_diagnostics, wrap_error(ErrorCode::NotificationFailed,
                ErrorOperation::WaitNotification, waited.error()));
            receiver_retry = now + config::notification_retry_interval;
        }
        // An invalid native handle must not turn pumpLoop into a busy loop.
        std::unique_lock lock(fallback_mutex);
        fallback.wait_until(lock, stop_source.get_token(), deadline, [] { return false; });
    }

    Result<void> close() {
        // run_hooks has joined/quiesced pump callers. Seal watchdog senders under
        // their own lock; the watchdog itself remains alive for cleanup reports.
        std::lock_guard lock(sender_mutex);
        active = false;
        auto sent = sender.close();
        auto received = receiver.close();
        if (!sent) {
            return std::unexpected(wrap_error(ErrorCode::CleanupFailed,
                                             ErrorOperation::CloseNotification, sent.error()));
        }
        if (!received) {
            return std::unexpected(wrap_error(ErrorCode::CleanupFailed,
                                             ErrorOperation::CloseNotification, received.error()));
        }
        return {};
    }
};

// Shared only by the watchdog and main dispatcher. The mutex protects every
// non-atomic field; finished keeps its existing sequentially consistent ordering.
struct RuntimeInbox {
    detail::ManagementLink management;
    detail::ContractReportStorage* diagnostics = nullptr;
    HostNotification* notification = nullptr;
    log::detail::Host* logs = nullptr;
    detail::ModuleParams* params = nullptr;
    rpc::detail::Host* rpc = nullptr;
    detail::ModuleQueries* queries = nullptr;
    detail::ModuleLocks* locks = nullptr; // Host owner outlives inbox/watchdog/hooks.
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<control::Frame> requests;
    std::atomic<bool> stopping{false};
    std::optional<Error> terminal_failure;
    Deadline local_stop_deadline = (Deadline::max)();
    std::chrono::milliseconds stop_grace{};
    std::uint16_t pending_completion = 0;
    bool completion_acknowledged = false;
    bool debug_gate_open = false;
    bool debug_released = false;
    std::optional<control::Frame> registration;
    std::uint64_t next_fault_request = detail::name_registration_request + 1;
    std::uint64_t pending_fault_request = 0;
    bool fault_acknowledged = false;
    std::atomic<bool> finished{false};

    void notify() {
        changed.notify_all();
        if (notification) {
            if (stopping.load()) {
                notification->cancel();
            } else {
                notification->wake();
            }
        }
    }
};

Result<Bootstrap> parse_bootstrap(const std::vector<std::string>& args) {
    if (args.size() < detail::bootstrap::argument_count ||
        args[detail::bootstrap::marker] != detail::bootstrap::version_marker) {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }

    const auto generation = parse_number(args[detail::bootstrap::generation]);
    const auto interval = parse_number(args[detail::bootstrap::heartbeat_interval]);
    const auto timeout = parse_number(args[detail::bootstrap::heartbeat_timeout]);
    const auto startup = parse_number(args[detail::bootstrap::startup_timeout]);
    const auto grace = parse_number(args[detail::bootstrap::stop_timeout]);
    if (!generation || !interval || !timeout || !startup || !grace) {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }

    const bool invalid_heartbeat =
        !valid_mid(*generation) || !*interval || *interval >= *timeout || *timeout > maximum_bootstrap_timeout_ms;
    if (invalid_heartbeat) {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }

    const bool invalid_startup_timeout = !*startup || *startup > maximum_bootstrap_timeout_ms;
    if (invalid_startup_timeout) {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }

    const bool invalid_stop_timeout = !*grace || *grace > maximum_stop_grace_ms;
    if (invalid_stop_timeout) {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }

    const auto& debug = args[detail::bootstrap::debug];
    if (debug != "0" && debug != "1") {
        return std::unexpected(Error{ErrorCode::InvalidBootstrap, ErrorOperation::Bootstrap});
    }
    return Bootstrap{*generation, *interval, *timeout, *startup, *grace, debug == "1"};
}

// Socket ownership transfers to Service only after a successful attach. The caller
// keeps Service alive through watchdog shutdown; failed setup releases local resources.
Result<std::shared_ptr<control::Session>> connect_to_central(control::Service& service,
                                                             const std::vector<std::string>& args,
                                                             const Bootstrap& bootstrap,
                                                             control::Options& options) {
    auto socket = osal::Socket::open(osal::AddressFamily::Local, osal::SocketType::Stream);
    if (!socket) {
        return std::unexpected(
            wrap_error(ErrorCode::EndpointFailed, ErrorOperation::Connect, socket.error()));
    }

    auto connected =
        socket->connect_until(osal::LocalEndpoint{args[detail::bootstrap::endpoint]},
                              control::Clock::now() + std::chrono::milliseconds(bootstrap.startup));
    if (!connected) {
        return std::unexpected(
            wrap_error(ErrorCode::EndpointFailed, ErrorOperation::Connect, connected.error()));
    }

    options.heartbeat_timeout_enabled = !bootstrap.debug;
    options.role = control::Role::Module;
    options.token = args[detail::bootstrap::token];
    options.generation = bootstrap.generation;
    options.heartbeat_interval = std::chrono::milliseconds(bootstrap.interval);
    options.heartbeat_timeout = std::chrono::milliseconds(bootstrap.timeout);
    options.handshake_timeout = std::chrono::milliseconds(bootstrap.startup);
    auto attached = service.attach(std::move(*socket), options);
    if (!attached) {
        return std::unexpected(
            wrap_error(ErrorCode::ChannelFailed, ErrorOperation::AttachChannel, attached.error()));
    }

    return *attached;
}

// Only the watchdog receives here. Preserve its typed fault when the channel is
// usable; the stop deadline still takes precedence over diagnostic delivery.
[[noreturn]] void watchdog_failure(const std::shared_ptr<control::Session>& session, RuntimeInbox& inbox,
                                   const Error& error, int exit_code, Deadline stop_deadline,
                                   std::uint32_t role = detail::primary_failure) noexcept {
#ifdef VINC_SHUTDOWN_TESTING
    shutdown_test::watchdog_failure(error, exit_code);
#endif
    if (inbox.locks) {
        if (inbox.queries) {
            inbox.queries->stop();
            inbox.management.stop();
        }
        inbox.locks->stop();
        inbox.params->stop();
        if (inbox.rpc) {
            inbox.rpc->stop();
        }
    }
    try {
        control::Frame report{control::Kind::Request, detail::lifecycle, detail::report_failure};
        {
            std::lock_guard lock(inbox.mutex);
            report.request = inbox.next_fault_request++;
            control::put_u32(report.payload, role);
            const auto encoded = detail::encode_error(error);
            report.payload.insert(report.payload.end(), encoded.begin(), encoded.end());
            if (!session->send(report)) {
                std::_Exit(exit_code);
            }
        }
        const auto deadline =
            (std::min)(stop_deadline, control::Clock::now() + config::module_error_report_timeout);
        while (control::Clock::now() < deadline) {
            auto response = session->receive_until(deadline);
            if (!response) {
                break;
            }
            if (response->kind == control::Kind::Response && response->domain == detail::lifecycle &&
                response->operation == detail::report_failure && response->request == report.request &&
                response->payload.empty()) {
                break;
            }
        }
    } catch (...) {
        // A broken channel or exhausted allocator cannot guarantee a final report.
    }
    std::_Exit(exit_code);
}

// Runs independently of constructors, hooks and destructors. Session loss and an
// expired stop grace use _Exit because application code may be stuck. No user hook runs here.
void watch_central(const std::shared_ptr<control::Session>& session, message_bus::Client& message_bus_client,
                   RuntimeInbox& inbox, std::chrono::milliseconds stop_grace, std::stop_token token) {
    auto stop_deadline = (vinc::Deadline::max)();
    auto notification_progress_at = control::Clock::now();
    auto notification_report_at = control::Clock::now();
    control::Bytes last_notification_report;
    try {
        while (!token.stop_requested()) {
            std::optional<Error> terminal;
            {
                std::lock_guard lock(inbox.mutex);
                stop_deadline = (std::min)(stop_deadline, inbox.local_stop_deadline);
                terminal = inbox.terminal_failure;
            }
            if (terminal) {
                watchdog_failure(session, inbox, *terminal, child_exit::application_exception, stop_deadline);
            }
            auto bus_progress = message_bus::detail::RuntimeAccess::progress_control(message_bus_client);
            if (!bus_progress) {
                watchdog_failure(session, inbox,
                    wrap_error(ErrorCode::BusFailed, ErrorOperation::Send, bus_progress.error()),
                    child_exit::central_lost, stop_deadline);
            }

            if (inbox.rpc) {
                auto progress = inbox.rpc->progress();
                if (!progress) {
                    watchdog_failure(session, inbox,
                        wrap_error(ErrorCode::RpcFailed, ErrorOperation::Send, progress.error()),
                        child_exit::central_lost, stop_deadline);
                }
            }
            if (inbox.notification) {
                if (inbox.stopping.load()) {
                    inbox.notification->cancel();
                } else if (inbox.rpc && inbox.rpc->ready()) {
                    inbox.notification->wake();
                }
                if (control::Clock::now() >= notification_progress_at) {
                    notification_progress_at = control::Clock::now() + config::notification_retry_interval;
                    inbox.notification->progress();
                    message_bus::detail::RuntimeAccess::progress_notifications(message_bus_client);
                }
            }
            if (inbox.notification && control::Clock::now() >= notification_report_at) {
                notification_report_at = control::Clock::now() + config::notification_report_interval;
                const auto status = inbox.notification->snapshot(message_bus_client);
                if (status.observed) {
                    control::Bytes payload;
                    detail::encode_notifications(payload, status);
                    if (payload != last_notification_report) {
                        control::Frame report{control::Kind::Event, detail::lifecycle, detail::notification_health};
                        report.payload = payload;
                        // Diagnostics must not close a healthy Module on backpressure.
                        // Keep the previous fingerprint so the next interval retries.
                        if (session->send(std::move(report))) {
                            last_notification_report = std::move(payload);
                        }
                    }
                }
            }
            if (inbox.logs) {
                inbox.logs->poll();
            }
            const auto poll_deadline =
                (std::min)(stop_deadline, control::Clock::now() + config::module_runtime_poll_interval);
            auto frame = session->receive_until(poll_deadline);
            if (inbox.finished.load()) {
                return;
            }
#ifdef VINC_SHUTDOWN_TESTING
            shutdown_test::after_finished_check(frame);
#endif

            if (control::Clock::now() >= stop_deadline) {
                watchdog_failure(session, inbox, Error{ErrorCode::StopDeadlineExpired, ErrorOperation::Stop},
                                 child_exit::stop_deadline_expired, stop_deadline, detail::cleanup_failure);
            }
            if (!frame) {
                if (frame.error().is(control::ErrorCode::Timeout) &&
                    session->state() != control::State::Closed) {
                    continue;
                }

                watchdog_failure(session, inbox,
                                 wrap_error(ErrorCode::CentralLost, ErrorOperation::Receive, frame.error()),
                                 child_exit::central_lost, stop_deadline);
            }
            if (frame->kind == control::Kind::Response && frame->domain == detail::management_domain) {
                auto received = inbox.management.receive(std::move(*frame));
                if (!received) {
                    watchdog_failure(session, inbox, received.error(), child_exit::central_lost, stop_deadline);
                }
                continue;
            }
            if (frame->kind == control::Kind::Response && frame->domain == detail::lifecycle &&
                frame->operation == detail::list_modules) {
                auto received = inbox.queries->receive(std::move(*frame));
                if (!received) {
                    watchdog_failure(session, inbox, received.error(), child_exit::central_lost, stop_deadline);
                }
                continue;
            }
            if (frame->kind == control::Kind::Response && frame->domain == detail::lifecycle &&
                frame->operation == detail::attach_lock) {
                auto received = inbox.locks->receive(std::move(*frame));
                if (!received) {
                    watchdog_failure(session, inbox, received.error(), child_exit::central_lost, stop_deadline);
                }
                continue;
            }
            if (frame->kind == control::Kind::Response && frame->domain == detail::lifecycle &&
                (frame->operation == detail::finishing || frame->operation == detail::completed)) {
                std::unique_lock lock(inbox.mutex);
                if (frame->operation != inbox.pending_completion ||
                    frame->request != detail::completion_request || !frame->payload.empty() ||
                    inbox.completion_acknowledged) {
                    lock.unlock();
                    watchdog_failure(session, inbox, Error{ErrorCode::Protocol, ErrorOperation::Finish},
                                     child_exit::central_lost, stop_deadline);
                }
                inbox.completion_acknowledged = true;
                inbox.notify();
            } else if (frame->kind == control::Kind::Response && frame->domain == detail::lifecycle &&
                frame->operation == detail::register_name &&
                frame->request == detail::name_registration_request) {
                std::unique_lock lock(inbox.mutex);
                if (inbox.registration) {
                    lock.unlock();
                    watchdog_failure(session, inbox, Error{ErrorCode::Protocol, ErrorOperation::RegisterName},
                                     child_exit::central_lost, stop_deadline);
                }

                inbox.registration = std::move(*frame);
                inbox.notify();
            } else if (frame->kind == control::Kind::Response && frame->domain == detail::lifecycle &&
                       frame->operation == detail::report_failure) {
                std::unique_lock lock(inbox.mutex);
                // A previous report may have exhausted its bounded wait. Its late acknowledgement
                // does not settle the currently pending report and is safe to discard.
                if (frame->request > detail::name_registration_request &&
                    frame->request < inbox.pending_fault_request && frame->payload.empty()) {
                    continue;
                }
                if (frame->request != inbox.pending_fault_request || !frame->payload.empty() ||
                    inbox.fault_acknowledged) {
                    lock.unlock();
                    watchdog_failure(session, inbox,
                                     Error{ErrorCode::Protocol, ErrorOperation::ReportFailure},
                                     child_exit::central_lost, stop_deadline);
                }
                inbox.fault_acknowledged = true;
                inbox.notify();
            } else if (frame->kind == control::Kind::Event && frame->domain == detail::lifecycle &&
                       frame->operation == detail::debug_continue) {
                std::unique_lock lock(inbox.mutex);
                if (!inbox.debug_gate_open || inbox.debug_released || !frame->payload.empty()) {
                    lock.unlock();
                    watchdog_failure(session, inbox, Error{ErrorCode::Protocol, ErrorOperation::ContinueDebug},
                                     child_exit::central_lost, stop_deadline);
                }
                inbox.debug_released = true;
                inbox.notify();
            } else if (frame->domain == rpc::detail::domain) {
                auto received = inbox.rpc->receive(std::move(*frame));
                if (!received) {
                    watchdog_failure(session, inbox,
                        wrap_error(ErrorCode::RpcFailed, ErrorOperation::Receive, received.error()),
                        child_exit::central_lost, stop_deadline);
                }
                inbox.notify();
            } else if (frame->domain == param::detail::domain) {
                auto received = inbox.params->receive(std::move(*frame));
                if (!received) {
                    watchdog_failure(session, inbox,
                        wrap_error(ErrorCode::ParamFailed, ErrorOperation::Receive, received.error()),
                        child_exit::central_lost, stop_deadline);
                }
                inbox.notify();
            } else if (frame->domain == message_bus::detail::message_bus_domain) {
                auto received =
                    message_bus::detail::RuntimeAccess::receive(message_bus_client, std::move(*frame));
#ifdef VINC_SHUTDOWN_TESTING
                shutdown_test::bus_result(received);
#endif
                if (!received) {
                    watchdog_failure(
                        session, inbox,
                        wrap_error(ErrorCode::BusFailed, ErrorOperation::Receive, received.error()),
                        child_exit::central_lost, stop_deadline);
                }
                inbox.notify();
            } else if (frame->kind == control::Kind::Event && frame->domain == detail::lifecycle &&
                       frame->operation == detail::stop) {
                if (!frame->payload.empty()) {
                    watchdog_failure(session, inbox, Error{ErrorCode::Protocol, ErrorOperation::Stop},
                                     child_exit::invalid_stop_message, stop_deadline);
                }
                if (inbox.queries) {
                    inbox.queries->stop();
                    inbox.management.stop();
                }
                inbox.locks->stop();
                inbox.params->stop();
                if (inbox.rpc) {
                    inbox.rpc->stop();
                }
                std::lock_guard lock(inbox.mutex);
                if (!inbox.stopping) {
                    inbox.stopping = true;
                    stop_deadline = control::Clock::now() + stop_grace;
                }
                inbox.notify();
            } else if (frame->kind == control::Kind::Request) {
                std::unique_lock lock(inbox.mutex);
                if (inbox.requests.size() >= pending_request_limit) {
                    lock.unlock();
                    watchdog_failure(session, inbox,
                                     Error{ErrorCode::CapacityExceeded, ErrorOperation::Receive},
                                     child_exit::central_lost, stop_deadline);
                }

                inbox.requests.push_back(std::move(*frame));
                inbox.notify();
            } else {
                watchdog_failure(session, inbox, Error{ErrorCode::Protocol, ErrorOperation::Receive},
                                 child_exit::central_lost, stop_deadline);
            }
        }
    } catch (...) {
        watchdog_failure(session, inbox, Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise},
                         child_exit::watchdog_exception, stop_deadline);
    }
}

// Wait before executing any Plugin code. Stop wakes the gate without loading the library.
// The existing receiver owns protocol progress; no polling or extra thread is needed here.
Result<bool> wait_debug_gate(const std::shared_ptr<control::Session>& session, RuntimeInbox& inbox) {
    std::unique_lock lock(inbox.mutex);
    inbox.debug_gate_open = true;
    auto sent = session->send({control::Kind::Event, detail::lifecycle, detail::debug_waiting});
    if (!sent) {
        inbox.debug_gate_open = false;
        return std::unexpected(wrap_error(ErrorCode::ChannelFailed, ErrorOperation::WaitDebugReady, sent.error()));
    }
    inbox.changed.wait(lock, [&] { return inbox.debug_released || inbox.stopping; });
    inbox.debug_gate_open = false;
    return !inbox.stopping;
}

// User code is an exception boundary. Expected hook failures keep their original cause.
template <class Function>
auto invoke_hook(ErrorOperation operation, Function&& function) -> decltype(function()) {
    try {
        auto result = function();
        if (!result) {
            // The Python hook ran, but its value could not be converted. This
            // is a lost reply, not a hook exception that should stop the Host.
            if (operation == ErrorOperation::CommandHook && result.error().is(ErrorCode::ReplyOutcomeUnknown)) {
                return result;
            }

            return std::unexpected(wrap_error(ErrorCode::HookFailed, operation, result.error()));
        }
        return result;
    } catch (const std::bad_alloc&) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, operation});
    } catch (...) {
        return std::unexpected(Error{ErrorCode::HookException, operation});
    }
}

Result<void> report_module_failure(const std::shared_ptr<control::Session>& session, RuntimeInbox& inbox,
                            const Error& error, std::uint32_t role) {
#ifdef VINC_MODULE_TESTING
    module_system::test::checkpoint(module_system::test::Point::ReportFailure);
#endif
    std::unique_lock lock(inbox.mutex);
    control::Frame report{control::Kind::Request, detail::lifecycle, detail::report_failure,
                          inbox.next_fault_request++};
    inbox.pending_fault_request = report.request;
    inbox.fault_acknowledged = false;
    control::put_u32(report.payload, role);
    const auto encoded = detail::encode_error(error);
    report.payload.insert(report.payload.end(), encoded.begin(), encoded.end());
    auto sent = session->send(std::move(report));
    if (!sent) {
        return std::unexpected(
            wrap_error(ErrorCode::ChannelFailed, ErrorOperation::ReportFailure, sent.error()));
    }
    // send() only enqueues. Wait for central storage before closing a healthy channel.
    const auto deadline = control::Clock::now() + config::module_error_report_timeout;
    if (!inbox.changed.wait_until(lock, deadline, [&] {
            return inbox.fault_acknowledged;
        })) {
        return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::ReportFailure});
    }
    return {};
}

Result<void> register_module_name(detail::ModuleObject& module, std::vector<std::string>& startup_args,
                                  const std::shared_ptr<control::Session>& session, RuntimeInbox& inbox,
                                  std::chrono::milliseconds timeout) {
    auto proposed = invoke_hook(ErrorOperation::NameHook, [&] {
        return module.on_name(startup_args);
    });
    if (!proposed) {
        return std::unexpected(proposed.error());
    }
    control::Frame claim{control::Kind::Request, detail::lifecycle, detail::register_name,
                         detail::name_registration_request};
    auto encoded = control::put_string(claim.payload, *proposed);
    if (!encoded) {
        return std::unexpected(
            wrap_error(ErrorCode::InvalidName, ErrorOperation::RegisterName, encoded.error()));
    }
    auto sent = session->send(std::move(claim));
    if (!sent) {
        return std::unexpected(
            wrap_error(ErrorCode::ChannelFailed, ErrorOperation::RegisterName, sent.error()));
    }

    std::unique_lock lock(inbox.mutex);
    const bool received = inbox.changed.wait_until(lock, control::Clock::now() + timeout, [&] {
        return inbox.registration.has_value() || inbox.stopping;
    });
    if (!received) {
        return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::RegisterName});
    }
    if (!inbox.registration) {
        return std::unexpected(Error{ErrorCode::Cancelled, ErrorOperation::RegisterName});
    }
    auto payload = detail::decode_response(inbox.registration->payload);
    if (!payload) {
        return std::unexpected(payload.error());
    }
    control::Reader reader(*payload);
    auto name = reader.string();
    if (!reader.done() || name != *proposed) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::RegisterName});
    }
    detail::ModuleMessageBusAccess::name(module, std::move(name));
    return {};
}

Result<control::Bytes> execute_request(detail::ModuleObject& module, const control::Frame& request) {
    if (request.domain != detail::commands ||
        (request.operation != detail::execute && request.operation != detail::complete)) {
        return std::unexpected(Error{ErrorCode::UnsupportedOperation, ErrorOperation::Receive});
    }
    auto args = control::decode_arguments(request.payload);
    if (!args) {
        return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::Receive, args.error()));
    }
    control::Bytes payload;
    control::put_u32(payload, detail::result_success);
    if (request.operation == detail::execute) {
        auto result = invoke_hook(ErrorOperation::CommandHook, [&] {
            return module.module_interface(std::move(*args));
        });
        if (!result) {
            return std::unexpected(result.error());
        }
        auto encoded = detail::encode_command_reply(*result);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::ReplyOutcomeUnknown, ErrorOperation::CommandHook,
                                              encoded.error()));
        }

        payload.insert(payload.end(), encoded->begin(), encoded->end());
    } else {
        auto result = invoke_hook(ErrorOperation::CompleteHook, [&] {
            return module.module_autoComplete(std::move(*args));
        });
        if (!result) {
            return std::unexpected(result.error());
        }
        auto encoded = control::encode_arguments(*result);
        if (!encoded) {
            return std::unexpected(
                wrap_error(ErrorCode::InvalidArgument, ErrorOperation::CompleteHook, encoded.error()));
        }
        if (encoded->size() > control::max_payload - detail::result_tag_bytes) {
            return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::CompleteHook});
        }
        payload.insert(payload.end(), encoded->begin(), encoded->end());
    }
    return payload;
}

Result<void> dispatch_request(detail::ModuleObject& module, const control::Frame& request,
                              const std::shared_ptr<control::Session>& session, bool fatal_errors = false) {
    auto payload = execute_request(module, request);
    control::Frame response{control::Kind::Response, request.domain, request.operation, request.request};
    response.payload = payload ? std::move(*payload) : detail::encode_failure(payload.error());
    auto sent = session->send(std::move(response));
    if (!sent) {
        return std::unexpected(wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Send, sent.error()));
    }
    if (!payload && fatal_errors) {
        const auto& error = payload.error();
        const bool application_error = error.is(ErrorCode::HookFailed) || error.is(ErrorCode::HookException) ||
                                       error.is(ErrorCode::ResourceExhausted);
        if (application_error) {
            return std::unexpected(error);
        }
    }
    return {};
}

// The Module owns Context; this adapter owns no thread or transport. RuntimeGuard
// outlives it and the Plugin remains loaded until every callback wrapper is destroyed.
class HostContext final : public detail::ContextRuntime {
    detail::ModuleObject& module_;
    std::shared_ptr<control::Session> session_;
    RuntimeInbox& inbox_;
    bool fatal_command_errors_;
public:
    HostContext(detail::ModuleObject& module, std::shared_ptr<control::Session> session,
                RuntimeInbox& inbox, bool fatal_errors = false)
        : module_(module), session_(std::move(session)), inbox_(inbox), fatal_command_errors_(fatal_errors) {
    }
    std::string_view module_name() const noexcept override {
        return module_.get_module_name();
    }
    Result<ModulePage> list_modules(MID after, Deadline deadline) override {
        return inbox_.queries->list_modules(after, deadline);
    }
    Result<CommandObject> manage(std::string_view method, const CommandObject& params, Deadline deadline) override {
        return inbox_.management.call(*session_, method, params, deadline);
    }
    bool living() const noexcept override {
        return !inbox_.stopping.load();
    }
    Result<void> report_health(Health level, std::string_view reason) override {
        // The Host mapping outlives the Module and all workers joined by
        // quiesce and on_stop. Only pre-stop admissions may finish.
        if (!living() || !inbox_.diagnostics) {
            return std::unexpected(Error{ErrorCode::NotRunning, ErrorOperation::ReportHealth});
        }
        return inbox_.diagnostics->publish_health(level, reason);
    }
    Result<std::uint64_t> commands() override {
        std::deque<control::Frame> requests;
        {
            std::lock_guard lock(inbox_.mutex);
            requests.swap(inbox_.requests);
        }
        std::uint64_t count = 0;
        for (const auto& request : requests) {
            if (!living()) {
                break;
            }
            auto dispatched = dispatch_request(module_, request, session_, fatal_command_errors_);
            if (!dispatched) {
                if (fatal_command_errors_) {
                    fail(dispatched.error());
                }
                return std::unexpected(dispatched.error());
            }
            ++count;
        }
        return count;
    }
    Result<std::unique_ptr<detail::ContextLock>> lock(std::uint64_t id, Deadline deadline) override {
        return inbox_.locks->lock(id, deadline);
    }
    void wake() override {
        if (inbox_.notification) {
            inbox_.notification->wake();
        }
    }
    void wait(Deadline deadline) override {
        if (inbox_.notification) {
            if (!inbox_.stopping.load()) {
                inbox_.notification->wait(deadline);
            }
            return;
        }
        // The no-endpoint fixture path follows the same caller/fallback deadline.
        deadline = (std::min)(deadline, control::Clock::now() + config::module_pump_idle_interval);
        std::unique_lock lock(inbox_.mutex);
        inbox_.changed.wait_until(lock, deadline, [&] {
            return inbox_.stopping.load() || !inbox_.requests.empty() ||
                   (inbox_.rpc && inbox_.rpc->ready());
        });
    }
    void fail(const Error& error) override {
        if (inbox_.queries) {
            inbox_.queries->stop();
            inbox_.management.stop();
        }
        inbox_.locks->stop();
        inbox_.params->stop();
        if (inbox_.rpc) {
            inbox_.rpc->stop();
        }
        std::lock_guard lock(inbox_.mutex);
        if (!inbox_.terminal_failure) {
            inbox_.terminal_failure = error;
        }
        inbox_.stopping.store(true);
        inbox_.local_stop_deadline = (std::min)(inbox_.local_stop_deadline,
            control::Clock::now() + inbox_.stop_grace);
        inbox_.notify();
    }
};

Result<void> completion_exchange(const std::shared_ptr<control::Session>& session,
                                 RuntimeInbox& inbox, std::uint16_t operation) {
    std::unique_lock lock(inbox.mutex);
    inbox.pending_completion = operation;
    inbox.completion_acknowledged = false;
    auto sent = session->send({control::Kind::Request, detail::lifecycle, operation, detail::completion_request});
    if (!sent) {
        return std::unexpected(wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Finish, sent.error()));
    }
    if (!inbox.changed.wait_until(lock, inbox.local_stop_deadline, [&] {
            return inbox.completion_acknowledged;
        })) {
        return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::Finish});
    }
    return {};
}

// Own the watchdog shutdown order even when allocation or a framework operation throws.
struct RuntimeGuard {
    RuntimeInbox& inbox;
    std::shared_ptr<control::Session> session;
    message_bus::Client& client;
    std::jthread watchdog;

    ~RuntimeGuard() {
        if (inbox.queries) {
            inbox.queries->stop();
            inbox.management.stop();
        }
        inbox.locks->stop();
        inbox.params->stop();
        if (inbox.rpc) {
            inbox.rpc->stop();
        }
        inbox.finished.store(true);
        // An admitted receive/dispatch iteration may have passed finished already.
        // Keep its adapters and transport alive until it has actually returned.
        // No inbox/adapter mutex may be held while joining the sole receiver.
        watchdog.request_stop();
#ifdef VINC_SHUTDOWN_TESTING
        shutdown_test::before_watchdog_join();
#endif
        if (watchdog.joinable()) {
            watchdog.join();
        }
#ifdef VINC_SHUTDOWN_TESTING
        shutdown_test::before_bus_shutdown();
#endif
        message_bus::detail::RuntimeAccess::shutdown(client);
#ifdef VINC_SHUTDOWN_TESTING
        shutdown_test::after_bus_shutdown();
#endif
        session->close();
    }
};

Result<void> start_and_dispatch(detail::ModuleObject& module, std::vector<std::string>& args,
                                const std::shared_ptr<control::Session>& session) {
    auto started = invoke_hook(ErrorOperation::StartHook, [&] {
        return module.on_start(args);
    });
    if (!started) {
        return std::unexpected(started.error());
    }
    control::Frame ready{control::Kind::Event, detail::lifecycle, detail::ready};
#ifdef VINC_MODULE_TESTING
    module_system::test::checkpoint(module_system::test::Point::Ready);
#endif
    auto encoded = detail::encode_ready(module.get_module_name(),
                                        detail::ModuleMessageBusAccess::seal_commands(module));
    if (!encoded) {
        return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::Ready, encoded.error()));
    }
    ready.payload = std::move(*encoded);
    auto sent = session->send(std::move(ready));
    if (!sent) {
        return std::unexpected(wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Ready, sent.error()));
    }
    return invoke_hook(ErrorOperation::MainHook, [&] {
        return module.main();
    });
}

Result<void> run_started_hooks(detail::ModuleObject& module, std::vector<std::string>& startup_args,
                               const std::shared_ptr<control::Session>& session, RuntimeInbox& inbox) {
    Result<void> running;
    try {
        running = start_and_dispatch(module, startup_args, session);
    } catch (const std::bad_alloc&) {
        running = std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Supervise});
    } catch (const std::system_error& error) {
        running = std::unexpected(Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise,
                                        osal::native_error(error.code())});
    } catch (...) {
        running = std::unexpected(Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise});
    }
    // Diagnostic delivery is best effort. It must not bypass the stop hook;
    // the independent watchdog still enforces the existing stop deadline.
    const auto report = [&](const Error& error, std::uint32_t role) noexcept {
        try {
            (void)report_module_failure(session, inbox, error, role);
        } catch (...) {
            // Keep the original failure; reporting cannot replace its cause.
        }
    };
    bool completed_locally = false;
    {
        std::lock_guard lock(inbox.mutex);
        completed_locally = running.has_value() && !inbox.stopping.load();
        inbox.stopping.store(true);
        inbox.local_stop_deadline = (std::min)(inbox.local_stop_deadline,
            control::Clock::now() + inbox.stop_grace);
        if (inbox.terminal_failure) {
            running = std::unexpected(*inbox.terminal_failure);
        }
        inbox.notify();
    }
    if (inbox.queries) {
        inbox.queries->stop();
        inbox.management.stop();
    }
    inbox.locks->stop();
    inbox.params->stop();
    if (inbox.rpc) {
        inbox.rpc->stop();
    }
    if (completed_locally && running) {
        running = completion_exchange(session, inbox, detail::finishing);
    }
    if (!running) {
        report(running.error(), detail::primary_failure);
    }
    const bool primary_reported = !running;
    // The stop deadline was started above, not after draining callbacks. Never
    // hold inbox.mutex while waiting: a returning callback may report a failure.
    detail::ModuleMessageBusAccess::quiesce(module);
    {
        std::lock_guard lock(inbox.mutex);
        if (running && inbox.terminal_failure) {
            running = std::unexpected(*inbox.terminal_failure);
        }
    }
    if (!primary_reported && !running) {
        report(running.error(), detail::primary_failure);
    }
    auto stopped = invoke_hook(ErrorOperation::StopHook, [&] {
        return module.on_stop();
    });
    if (!stopped) {
        report(stopped.error(), detail::cleanup_failure);
    }
    {
        std::lock_guard lock(inbox.mutex);
        if (running && inbox.terminal_failure) {
            running = std::unexpected(*inbox.terminal_failure);
        }
    }
    if (!running) {
        return std::unexpected(running.error());
    }
    return stopped;
}

Result<void> run_hooks(const std::vector<std::string>& args, const Bootstrap& bootstrap,
                       const std::shared_ptr<control::Session>& session,
                       const std::shared_ptr<message_bus::Client>& client, RuntimeInbox& inbox,
                       detail::ModuleSource& source) {
    auto module = invoke_hook(ErrorOperation::ConstructModule, [&]() -> Result<detail::RuntimeModule> {
        auto instance = source.create();
        if (!instance) {
            return std::unexpected(instance.error());
        }
        if (!(*instance)) {
            return std::unexpected(Error{ErrorCode::InvalidFactory, ErrorOperation::ConstructModule});
        }
        return instance;
    });
    if (!module) {
        return std::unexpected(module.error());
    }
    detail::ModuleMessageBusAccess::identify(**module, bootstrap.generation);
    std::vector<std::string> startup_args(args.begin() + detail::bootstrap::argument_count, args.end());
    auto registered = register_module_name(**module, startup_args, session, inbox,
                                           std::chrono::milliseconds(bootstrap.startup));
    if (!registered) {
        return std::unexpected(registered.error());
    }
    HostContext context_runtime(**module, session, inbox, source.fatal_command_errors());
    inbox.params->identify((*module)->get_module_name());
    detail::ModuleMessageBusAccess::attach(**module, client, context_runtime, *inbox.params, inbox.logs, *inbox.rpc);
    auto result = run_started_hooks(**module, startup_args, session, inbox);
#ifdef VINC_SHUTDOWN_TESTING
    shutdown_test::hooks_result(result);
#endif
    // Destroy user state and callback closures while both Host adapter and Plugin exist.
    module->reset();
    if (!result) {
        return result;
    }
    bool needs_completion = false;
    {
        std::lock_guard lock(inbox.mutex);
        needs_completion = inbox.pending_completion == detail::finishing;
    }
    if (needs_completion) {
        return completion_exchange(session, inbox, detail::completed);
    }
    return {};
}

int exit_with_error(int status, const Error& error) noexcept {
    try {
        std::cerr << error_to_string(error) << '\n';
    } catch (...) {
        // Numeric OS exit remains observable even if formatting/output allocation fails.
    }
    return status;
}

} // namespace

// Framework bootstrap arguments precede application arguments; use ModuleManager to launch.
int detail::run_module_runtime(const std::vector<std::string>& args, ModuleSource& source) {
    try {
        auto bootstrap = parse_bootstrap(args);
        if (!bootstrap) {
            return exit_with_error(child_exit::invalid_bootstrap, bootstrap.error());
        }
        auto fault_storage = detail::ContractReportStorage::open(args[detail::bootstrap::fault_storage], bootstrap->generation);
        if (!fault_storage) {
            return exit_with_error(child_exit::invalid_bootstrap, fault_storage.error());
        }
        detail::HostRuntimeServices runtime_services(**fault_storage);
        auto bound = runtime_services.bind_host();
        if (!bound) {
            return exit_with_error(child_exit::invalid_bootstrap, bound.error());
        }

        struct SourceGuard {
            ModuleSource& source;
            ~SourceGuard() {
                source.clear();
            }
        } source_guard{source};
        auto service = control::Service::create(central_session_limit);
        if (!service) {
            return exit_with_error(
                child_exit::connection_failed,
                wrap_error(ErrorCode::ServiceFailed, ErrorOperation::Create, service.error()));
        }
        control::Options options;
        auto connected = connect_to_central(**service, args, *bootstrap, options);
        if (!connected) {
            return exit_with_error(child_exit::connection_failed, connected.error());
        }
        auto session = *connected;
        auto opened = session->wait_open(control::Clock::now() + options.handshake_timeout);
        if (!opened) {
            return exit_with_error(
                child_exit::handshake_failed,
                wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Connect, opened.error()));
        }
        auto client = message_bus::detail::RuntimeAccess::create(session, bootstrap->generation);
        if (!client) {
            // Before the dispatcher exists, receive this acknowledgement synchronously.
            const auto error =
                wrap_error(ErrorCode::BusFailed, ErrorOperation::AccessMessageBus, client.error());
            control::Frame report{control::Kind::Request, detail::lifecycle, detail::report_failure,
                                  detail::name_registration_request + 1};
            control::put_u32(report.payload, detail::primary_failure);
            const auto encoded = detail::encode_error(error);
            report.payload.insert(report.payload.end(), encoded.begin(), encoded.end());
            if (session->send(std::move(report))) {
                (void)session->receive_until(control::Clock::now() + config::module_error_report_timeout);
            }
            return child_exit::application_exception;
        }

        auto logs = log::detail::Host::connect(**service, args[detail::bootstrap::endpoint], options);
        detail::ModuleLocks locks(session, bootstrap->generation);
        detail::ModuleQueries queries(session);
        detail::ModuleParams params(session, locks);
        rpc::detail::Host rpc(session);
        HostNotification notification;
        RuntimeInbox inbox;
        inbox.diagnostics = fault_storage->get();
        inbox.notification = &notification;
        inbox.logs = logs.get();
        inbox.params = &params;
        inbox.rpc = &rpc;
        inbox.locks = &locks;
        inbox.queries = &queries;
        inbox.stop_grace = std::chrono::milliseconds(bootstrap->grace);
        RuntimeGuard guard{inbox, session, **client, {}};
        try {
            guard.watchdog = std::jthread([&](std::stop_token token) {
                watch_central(session, **client, inbox, std::chrono::milliseconds(bootstrap->grace), token);
#ifdef VINC_SHUTDOWN_TESTING
                shutdown_test::watchdog_exited();
#endif
            });
            auto result = [&]() -> Result<void> {
                auto receiving = notification.open(args[detail::bootstrap::notification]);
                if (!receiving) {
                    return std::unexpected(receiving.error());
                }

                if (bootstrap->debug) {
                    auto released = wait_debug_gate(session, inbox);
                    if (!released) {
                        return std::unexpected(released.error());
                    }
                    if (!*released) {
                        return {};
                    }
                }
                auto prepared = source.prepare(args, runtime_services.services());
                if (!prepared) {
                    return std::unexpected(prepared.error());
                }
                return run_hooks(args, *bootstrap, session, *client, inbox, source);
            }();
#ifdef VINC_SHUTDOWN_TESTING
            shutdown_test::runtime_result(result);
#endif
            auto closed = notification.close();
            if (!result) {
                // Already reported failures are not duplicated; early factory/name failures use this path.
                bool needs_report = false;
                {
                    std::lock_guard lock(inbox.mutex);
                    needs_report = inbox.next_fault_request == detail::name_registration_request + 1;
                }
                if (needs_report) {
                    (void)report_module_failure(session, inbox, result.error(), detail::primary_failure);
                }
                if (!closed) {
                    (void)report_module_failure(session, inbox, closed.error(), detail::cleanup_failure);
                }
                return child_exit::application_exception;
            }
            if (!closed) {
                (void)report_module_failure(session, inbox, closed.error(), detail::cleanup_failure);
            }
            return 0;
        } catch (const std::system_error& error) {
            if (guard.watchdog.joinable()) {
                (void)report_module_failure(session, inbox,
                                     Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise,
                                           osal::native_error(error.code())},
                                     detail::primary_failure);
            } else {
                return exit_with_error(child_exit::application_exception,
                                       Error{ErrorCode::ThreadFailed, ErrorOperation::StartWorker,
                                             osal::native_error(error.code())});
            }
        } catch (const std::bad_alloc&) {
            // Reporting allocates; exhaustion cannot guarantee transport diagnostics.
            return child_exit::application_exception;
        } catch (...) {
            (void)report_module_failure(session, inbox,
                                 Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise},
                                 detail::primary_failure);
        }
    } catch (...) {
        // OS entry boundary: no exception escapes main. Central still observes the actual OS exit.
    }
    return child_exit::application_exception;
}
} // namespace vinc
