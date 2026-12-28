#include "../../../../tests/support/manager.hpp"
// Exercise actual implementation boundaries with test-only OSAL result injection.
#include "../src/socket_shell.cpp"
#include "../src/shell.cpp"
#include "input_pipe.hpp"
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <utility>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#endif

using namespace vinc;
using namespace std::chrono_literals;
namespace {
constexpr auto test_timeout = 4s;
constexpr auto poll_delay = 5ms;
std::atomic<bool> fail_poll{false};
bool fail_input = false;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class T> T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
    return std::move(*result);
}
void take(Result<void> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}
template<class F> bool eventually(F predicate, Deadline deadline = std::chrono::steady_clock::now() + test_timeout) {
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(poll_delay);
    }
    return false;
}
Error os_error(osal::ErrorCode code) {
    return Error{code, osal::ErrorOperation::AcceptSocket,
                 NativeError{NativeErrorSource::LinuxErrno, 123}};
}

// Only the idle fixture reads this on the thread driving handle_ready_event().
thread_local std::optional<Error> last_accept_error;

enum class Injection { Repeat, Once, AfterConnect };

struct AcceptPlan {
    const osal::Socket* listener = nullptr;
    Error error;
    Injection mode = Injection::Repeat;
    Deadline deadline{};
    std::size_t calls = 0;
    bool connected = false;
    bool timed_out = false;
    osal::SocketRegistration ready{};
    osal::SocketRegistration first_ready{};
    bool retried_on_readable = false;
    Deadline first_call{};
    Deadline retry{};
};

std::mutex injection_mutex;
std::condition_variable injection_changed;
AcceptPlan plan;

// The worker only borrows the listener identity. The shared state outlives
// this guard so a failed connect can always release a waiting worker.
struct AcceptFault {
    AcceptFault(const osal::Socket& listener, osal::ErrorCode code,
                Injection mode = Injection::Repeat, Deadline deadline = {}) {
        std::lock_guard lock(injection_mutex);
        check(!plan.listener, "overlapping accept injections");
        plan = {&listener, os_error(code), mode, deadline};
    }
    AcceptFault(const AcceptFault&) = delete;
    AcceptFault& operator=(const AcceptFault&) = delete;

    ~AcceptFault() {
        std::lock_guard lock(injection_mutex);
        plan = {};
        injection_changed.notify_all();
    }

    void release_after_connect() {
        std::unique_lock lock(injection_mutex);
        const bool entered = injection_changed.wait_until(lock, plan.deadline, [] {
            return plan.calls != 0;
        });
        check(entered && !plan.timed_out && std::chrono::steady_clock::now() < plan.deadline,
              "listener fault did not rendezvous with the connected client");
        plan.connected = true;
        injection_changed.notify_all();
    }

    AcceptPlan snapshot() const {
        std::lock_guard lock(injection_mutex);
        return plan;
    }
};

std::optional<Error> injected_error(osal::Socket& listener) {
    std::unique_lock lock(injection_mutex);
    if (plan.listener != &listener) {
        return {};
    }

    ++plan.calls;
    if (plan.calls == 1) {
        plan.first_call = std::chrono::steady_clock::now();
        plan.first_ready = std::exchange(plan.ready, {});
    } else if (plan.mode == Injection::Once) {
        if (plan.calls == 2) {
            plan.retry = std::chrono::steady_clock::now();
            plan.retried_on_readable = plan.first_ready.value && plan.ready == plan.first_ready;
        }
        return {};
    }
    if (plan.mode == Injection::AfterConnect) {
        injection_changed.notify_all();
        const auto deadline = plan.deadline;
        // The condition variable drops injection_mutex while connect is in flight.
        const bool released = injection_changed.wait_until(lock, deadline, [] {
            return plan.connected || !plan.listener;
        });
        if (!plan.listener) {
            return {};
        }
        if (!released) {
            plan.timed_out = true;
            return os_error(osal::ErrorCode::Timeout);
        }
    }
    return plan.error;
}

osal::Socket connect(osal::IpEndpoint endpoint, const char* role, Deadline deadline) {
    auto socket = take(osal::Socket::open(osal::address_family(endpoint), osal::SocketType::Stream));
    auto connected = socket.connect_until(endpoint, deadline);
    if (!connected) {
        throw std::runtime_error(std::string(role) + " connect failed, " + error_to_string(connected.error()));
    }
    return socket;
}
}
namespace vinc::shell::test {
Result<osal::Socket> accept(osal::Socket& listener) {
    last_accept_error = injected_error(listener);
    if (last_accept_error) {
        return std::unexpected(*last_accept_error);
    }
    auto accepted = listener.try_accept();
    if (!accepted) {
        last_accept_error = accepted.error();
    }
    return accepted;
}
Result<std::size_t> wait(osal::SocketPoller& poller, std::span<osal::SocketReadyEvent> events,
                         vinc::Deadline deadline) {
    if (fail_poll.exchange(false)) {
        return std::unexpected(Error{osal::ErrorCode::SystemError, osal::ErrorOperation::WaitSocket});
    }
    auto count = poller.wait_until(events, deadline);
    if (count && *count == 1 && events.front().events == osal::SocketEvents::Readable) {
        std::lock_guard lock(injection_mutex);
        if (plan.mode == Injection::Once) {
            plan.ready = events.front().registration;
        }
    }
    return count;
}
}
namespace input_pipe_test {
void checkpoint() {
    if (fail_input) {
        throw std::runtime_error("injected stdin installation failure");
    }
}
}
namespace vinc::shell {
struct SocketShellTestAccess {
    static const osal::Socket& listener(SocketShell& server) {
        return server.impl_->listener;
    }

    static auto idle(ModuleManager& manager, ScriptService& scripts) {
        SocketShellOptions options;
        options.port = 0;
        auto impl = std::make_unique<SocketShell::Impl>(manager, scripts, options,
                        take(osal::SocketPoller::create(config::shell_socket_poller_capacity)));
        take(impl->initialize());
        return std::unique_ptr<SocketShell>(new SocketShell(std::move(impl)));
    }

    // Idle servers have no worker. Drive only the listener until this client
    // owns a registered Session, sharing one deadline across every attempt.
    static Result<void> accept_pending(SocketShell& server, const osal::Socket& client,
                                       Deadline deadline, std::size_t& attempts) {
        auto& impl = *server.impl_;
        const auto registration = impl.listener_registration;
        check(impl.sessions.empty() && registration.value && !server.failure(), "expected fresh listener");
        std::array<osal::SocketReadyEvent, 1> events{};
        do {
            auto count = impl.poller.wait_until(events, deadline);
            if (!count) {
                return std::unexpected(count.error());
            }
            const auto& event = events.front();
            check(*count == 1 && event.registration == registration &&
                      event.events == osal::SocketEvents::Readable,
                  "expected only listener readability during setup");

            ++attempts;
            last_accept_error.reset();
            auto handled = impl.handle_ready_event(event);
            if (!handled) {
                return std::unexpected(handled.error());
            }
            if (const auto failure = server.failure()) {
                return std::unexpected(*failure);
            }
            check(impl.listener && impl.listener_registration == registration && !impl.accept_retry_at,
                  "listener disabled or paused during setup");
            if (!impl.sessions.empty()) {
                check(impl.sessions.size() == 1, "expected exactly one Session");
                const auto& session = *impl.sessions.front();
                check(session.socket && session.registration.value &&
                          take(session.socket.peer_address()) == take(client.local_address()),
                      "registered Session must belong to the connected client");
                return {};
            }

            check(last_accept_error && last_accept_error->is(osal::ErrorCode::WouldBlock),
                  "accept made no progress without WouldBlock");
            // A level-triggered listener can stay readable during contention.
            // Rate-limit repeated no-progress events without extending the deadline.
            if (attempts > 1) {
                std::this_thread::sleep_until((std::min)(deadline, Clock::now() + poll_delay));
            }
        } while (Clock::now() < deadline);
        return std::unexpected(Error{osal::ErrorCode::Timeout, osal::ErrorOperation::AcceptSocket});
    }

    static auto prepare_client(SocketShell& server, const char* role) {
        const auto start = Clock::now();
        const auto deadline = start + test_timeout;
        auto client = connect(server.endpoint(), role, deadline);
        std::size_t attempts = 0;
        auto accepted = accept_pending(server, client, deadline, attempts);
        if (!accepted) {
            const auto& impl = *server.impl_;
            std::cerr << role << " setup failed, attempts=" << attempts
                      << " sessions=" << impl.sessions.size()
                      << " listener=" << impl.listener_registration.value
                      << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                                                Clock::now() - start).count() << '\n';
            take(accepted);
        }
        return client;
    }

    static void check_setup_failures(ModuleManager& manager, ScriptService& scripts) {
        auto server = idle(manager, scripts);
        const auto deadline = Clock::now() + test_timeout;
        auto client = connect(server->endpoint(), "setup failure probe", deadline);
        // Do not charge the real TCP handshake against the short negative
        // probe. A level-triggered read stays pending until we actually accept.
        std::array<osal::SocketReadyEvent, 1> events{};
        check(take(server->impl_->poller.wait_until(events, deadline)) == 1 &&
                  events.front().registration == server->impl_->listener_registration &&
                  events.front().events == osal::SocketEvents::Readable,
              "setup probe requires a pending connection");
        std::size_t attempts = 0;
        {
            AcceptFault blocked(listener(*server), osal::ErrorCode::WouldBlock);
            const auto cutoff = (std::min)(deadline, Clock::now() + poll_delay);
            auto result = accept_pending(*server, client, cutoff, attempts);
            check(!result && result.error().is(osal::ErrorCode::Timeout) &&
                      result.error().is_operation(osal::ErrorOperation::AcceptSocket) &&
                      Clock::now() >= cutoff && blocked.snapshot().calls == attempts &&
                      attempts != 0 && !server->failure(),
                  "persistent WouldBlock exhausts a single setup deadline");
        }
        {
            attempts = 0;
            AcceptFault fatal(listener(*server), osal::ErrorCode::InvalidArgument);
            auto result = accept_pending(*server, client, deadline, attempts);
            check(!result && result.error() == wrap_error(ErrorCode::SocketFailed, ErrorOperation::Accept,
                                                         os_error(osal::ErrorCode::InvalidArgument)) &&
                      attempts == 1 && fatal.snapshot().calls == 1,
                  "unexpected accept error must fail setup on the first attempt");
        }
    }

    static void check_broken_poller_cleanup(SocketShell& server) {
        auto& impl = *server.impl_;
        auto client = prepare_client(server, "broken poller");
        // Existing registrations no longer belong to this replacement poller.
        // Both modify and cleanup/remove fail; native sockets must still close.
        impl.poller = take(osal::SocketPoller::create(config::shell_socket_poller_capacity));
        // A stale registration must fail in modify(), before the first wait.
        fail_poll.store(true);
        impl.run();
        check(fail_poll.exchange(false), "broken poller unexpectedly reached wait");
        const Error missing{osal::ErrorCode::NotFound, osal::ErrorOperation::RegisterSocket};
        check(server.failure() == wrap_error(ErrorCode::SocketFailed, ErrorOperation::RegisterSocket, missing),
              "retain the stale registration error");
        check(!impl.listener && !impl.listener_registration.value && !server.status().accepting &&
                  impl.sessions.empty() && !server.shutdown_requested(),
              "poller registration loss cannot leave unserviced sockets alive");
    }
    static void check_boundaries(SocketShell& server) {
        auto& impl = *server.impl_;
        SocketShell::Impl::Session queue(100, "fixture");
        queue.sending_text = "in flight";
        for (std::size_t index = 1; index < config::shell_socket_queue_items; ++index) {
            check(impl.enqueue(queue, "queued"), "admit exactly 128 total items");
        }
        check(!impl.enqueue(queue, "overflow") && queue.disconnect_requested,
              "in-flight item counts toward queue capacity");

        osal::Socket client;
        {
            AcceptFault first(impl.listener, osal::ErrorCode::WouldBlock, Injection::Once);
            client = prepare_client(server, "accept boundaries");
            check(first.snapshot().calls >= 2, "retry transient WouldBlock during setup");
        }
        auto inject_pass = [&](osal::ErrorCode code) {
            AcceptFault fault(impl.listener, code);
            take(impl.accept());
        };
        inject_pass(osal::ErrorCode::WouldBlock);
        check(!server.failure(), "WouldBlock has no diagnostic");
        inject_pass(osal::ErrorCode::ConnectionReset);
        check(server.status().failures == config::shell_socket_accept_budget && impl.listener,
              "connection failures retain listener and obey per-pass budget");
        inject_pass(osal::ErrorCode::ResourceExhausted);
        check(impl.listener && !impl.listener_registration.value && impl.accept_retry_at &&
                  !server.status().accepting,
              "resource pressure suspends watch without closing listener");
        check(impl.sessions.front()->socket && !server.shutdown_requested(), "existing client survives");
        take(impl.register_listener());
        inject_pass(osal::ErrorCode::InvalidArgument);
        check(!impl.listener && impl.sessions.front()->socket && !server.shutdown_requested(),
              "listener failure preserves existing client and framework");
        const auto error = server.failure();
        check(error && error->is(shell::ErrorCode::SocketFailed) &&
                  error->is_operation(shell::ErrorOperation::Accept) && !error->causes().empty(),
              "accept retains layered diagnostics");
    }
};
}
namespace vinc {
struct ShellTestAccess {
    static auto status(Shell& shell) {
        return shell.impl_->remote->status();
    }
};
}
namespace {
void test_input_rollback() {
    // Prime CRT exception bookkeeping before comparing native resource counts.
    fail_input = true;
    try {
        InputPipe input;
    } catch (const std::runtime_error&) {
    }
#ifdef _WIN32
    const auto original = GetStdHandle(STD_INPUT_HANDLE);
    DWORD before = 0;
    check(GetProcessHandleCount(GetCurrentProcess(), &before), "count initial handles");
#else
    struct stat before{};
    check(fstat(STDIN_FILENO, &before) == 0, "inspect initial stdin");
    const auto count_descriptors = [] {
        int count = 0;
        constexpr int inspected_descriptors = 1024;
        for (int descriptor = 0; descriptor < inspected_descriptors; ++descriptor) {
            if (fcntl(descriptor, F_GETFD) >= 0) {
                ++count;
            }
        }
        return count;
    };
    const auto descriptors_before = count_descriptors();
#endif
    fail_input = true;
    constexpr int rollback_attempts = 32;
    for (int attempt = 0; attempt < rollback_attempts; ++attempt) {
        bool failed = false;
        try {
            InputPipe input;
        } catch (const std::runtime_error&) {
            failed = true;
        }
        check(failed, "inject acquisition failure");
    }
    fail_input = false;
#ifdef _WIN32
    DWORD after = 0;
    check(GetProcessHandleCount(GetCurrentProcess(), &after), "count final handles");
    check(before == after && original == GetStdHandle(STD_INPUT_HANDLE), "rollback handles and stdin");
#else
    struct stat after{};
    check(fstat(STDIN_FILENO, &after) == 0 && before.st_dev == after.st_dev && before.st_ino == after.st_ino &&
              descriptors_before == count_descriptors(), "rollback descriptors and stdin");
#endif
    InputPipe succeeding;
    succeeding.send("ok\n");
}

void expect_prompt(osal::Socket& client, std::string_view expected, Deadline deadline) {
    constexpr std::size_t chunk_size = 4096;
    std::array<std::byte, chunk_size> bytes{};
    std::string reply;
    while (reply.find("VINC > ") == std::string::npos) {
        const auto received = take(client.receive_until(bytes, deadline));
        check(!received.eof && received.bytes != 0, "connection closed before Shell prompt");
        // Inspect only initialized wire bytes. Never print the recovery token.
        reply.append(reinterpret_cast<const char*>(bytes.data()), received.bytes);
        check(reply.size() <= config::shell_socket_queue_bytes, "oversized Shell reply");
    }
    check(reply.find(expected) != std::string::npos, "unexpected Shell reply before prompt");
}

void check_help(osal::Socket& client) {
    const auto deadline = std::chrono::steady_clock::now() + test_timeout;
    constexpr std::string_view command = "help\n";
    auto bytes = std::as_bytes(std::span(command));
    while (!bytes.empty()) {
        const auto sent = take(client.send_until(bytes, deadline));
        check(sent != 0, "no progress sending help");
        bytes = bytes.subspan(sent);
    }
    expect_prompt(client, "[Commands]", deadline);
}

void test_accept_backoff() {
    auto manager = take(vinc::test::create_manager());
    shell::ScriptService scripts(*manager);
    shell::SocketShellOptions options;
    options.port = 0;
    auto server = take(shell::SocketShell::create(*manager, scripts, options));
    const auto deadline = std::chrono::steady_clock::now() + test_timeout;
    AcceptFault pressure(shell::SocketShellTestAccess::listener(*server),
                         osal::ErrorCode::ResourceExhausted, Injection::Once);
    auto client = connect(server->endpoint(), "backoff", deadline);
    expect_prompt(client, "Resume code: ", deadline);
    // Measure the worker's attempts, independent of when the test thread runs.
    const auto fault = pressure.snapshot();
    check(fault.calls >= 2 && fault.retry - fault.first_call >= config::shell_socket_accept_retry_initial,
          "resource pressure must delay the next accept");
    const auto status = server->status();
    check(status.running && status.accepting && status.failures == 1 && !server->shutdown_requested(),
          "listener recovers and accepts pending connection");
    server->finish_shutdown();
}

void test_worker_accept_retry() {
    auto manager = take(vinc::test::create_manager());
    shell::ScriptService scripts(*manager);
    shell::SocketShellOptions options;
    options.port = 0;
    auto server = take(shell::SocketShell::create(*manager, scripts, options));
    const auto deadline = std::chrono::steady_clock::now() + test_timeout;
    AcceptFault first(shell::SocketShellTestAccess::listener(*server), osal::ErrorCode::WouldBlock,
                      Injection::Once);
    auto client = connect(server->endpoint(), "worker retry", deadline);
    // No other connection or wake can drive the second accept.
    expect_prompt(client, "Resume code: ", deadline);
    check(first.snapshot().retried_on_readable, "worker must wait for listener readiness again");
    check_help(client);
    const auto status = server->status();
    check(status.running && status.accepting && !status.failures && !status.last_failure &&
              !server->shutdown_requested(), "WouldBlock must leave the worker healthy");
    server->finish_shutdown();
    check(!server->status().running, "retry worker stopped");
}

void test_listener_isolation() {
    auto manager = take(vinc::test::create_manager());
    shell::ScriptService scripts(*manager);
    shell::SocketShellOptions options;
    options.port = 0;
    auto server = take(shell::SocketShell::create(*manager, scripts, options));
    const auto deadline = std::chrono::steady_clock::now() + test_timeout;
    auto client = connect(server->endpoint(), "existing client", deadline);
    expect_prompt(client, "Resume code: ", deadline);
    {
        const auto cutoff = std::chrono::steady_clock::now() + test_timeout;
        AcceptFault reject(shell::SocketShellTestAccess::listener(*server), osal::ErrorCode::InvalidArgument,
                           Injection::AfterConnect, cutoff);
        auto rejected_client = connect(server->endpoint(), "listener fault trigger", cutoff);
        reject.release_after_connect();
        check(eventually([&] {
            return !server->status().accepting;
        }, cutoff), "listener is disabled");
        const auto fault = reject.snapshot();
        const auto status = server->status();
        check(fault.calls == 1 && !fault.timed_out && status.failures == 1 &&
                  status.last_failure == wrap_error(shell::ErrorCode::SocketFailed,
                                                    shell::ErrorOperation::Accept, fault.error),
              "only the injected listener fault disables admission");
    }
    check_help(client);
    check(server->status().running && !server->shutdown_requested(), "network worker and framework survive");
    server->finish_shutdown();
}

void test_worker_isolation(const char* helper) {
    auto manager = take(vinc::test::create_manager());
    std::ostringstream output;
    auto local = take(Shell::create(*manager, output));
    take(manager->register_module_type({"shellHelper", std::filesystem::absolute(helper), {}}));
    const auto directory = std::filesystem::current_path() /
        ("shell-faults-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    struct DirectoryGuard {
        std::filesystem::path path;
        ~DirectoryGuard() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } directory_guard{directory};
    const auto module = take(manager->start_module("shellHelper", {"--name", "alive", "normal", take(osal::path_to_utf8(directory))}));
    take(manager->wait_started(module));
    shell::SocketShellOptions options;
    options.port = 0;
    take(local->start_socket_shell(options));
    InputPipe input;
    std::atomic<bool> survived{false};
    std::jthread feeder([&] {
        fail_poll.store(true);
        const bool stopped = eventually([&] {
                  return !ShellTestAccess::status(*local).running;
              });
        const auto snapshot = manager->inspect(module);
        survived.store(stopped && snapshot && snapshot->state == ModuleState::Running);
        input.send("help\nexit\n");
    });
    take(local->run());
    feeder.join();
    check(survived.load(), "poller failure does not stop module");
    check(output.str().find("[Modules]") != std::string::npos &&
              output.str().find("Socket Shell diagnostic") != std::string::npos,
          "local shell remains usable and reports isolated failure");
    const auto state = manager->inspect(module);
    check(state && state->state == ModuleState::Stopped, "explicit exit still performs full shutdown");
}
}
int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    try {
        take(shell::initialize_tcl(argv[0]));
        test_input_rollback();
        {
            auto manager = take(vinc::test::create_manager());
            shell::ScriptService scripts(*manager);
            auto server = shell::SocketShellTestAccess::idle(*manager, scripts);
            shell::SocketShellTestAccess::check_boundaries(*server);
            auto broken = shell::SocketShellTestAccess::idle(*manager, scripts);
            shell::SocketShellTestAccess::check_broken_poller_cleanup(*broken);
            shell::SocketShellTestAccess::check_setup_failures(*manager, scripts);
        }
        test_accept_backoff();
        test_worker_accept_retry();
        test_listener_isolation();
        test_worker_isolation(argv[1]);
        std::cout << "Shell fault tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
