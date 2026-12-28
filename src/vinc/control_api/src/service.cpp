#include <vinc/control_api/service.hpp>
#include <vinc/control_api/detail/endpoint.hpp>
#include <vinc/control_api/detail/protocol.hpp>
#include <vinc/module/detail/management.hpp>
#include <vinc/osal/socket_poller.hpp>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <set>
#include <thread>

namespace vinc::control_api {
namespace {
using Clock = std::chrono::steady_clock;
using Events = osal::SocketEvents;
using Registration = osal::SocketRegistration;
constexpr int client_limit = 16;
constexpr std::size_t per_client = 8;
constexpr std::size_t total_requests = 32;
constexpr std::size_t worker_count = 4;
constexpr std::size_t read_chunk = 8192;
constexpr auto transfer_budget = std::chrono::seconds(5);
constexpr auto management_budget = std::chrono::seconds(5);
// Bound the time to the next Manual pump even when no sockets are active.
constexpr auto pump_interval = std::chrono::milliseconds(25);

struct Job {
    Registration client;
    detail::Request request;
    Deadline deadline;
};

struct Output {
    std::string id;
    std::string line;
    Deadline deadline;
    std::size_t sent = 0;
};

struct Completion {
    Registration client;
    Output output;
};

struct Client {
    osal::Socket stream;
    Registration token;
    bool discovered = false;
    Deadline partial = Deadline::max();
    std::string line;
    std::set<std::string> outstanding;
    std::deque<Output> replies;

    bool expired(Deadline now) const {
        return partial <= now || (!replies.empty() && replies.front().deadline <= now);
    }
};

Error transport_error(const Error& cause, ErrorOperation operation) {
    return wrap_error(ErrorCode::TransportFailed, operation, cause);
}

Result<CommandObject> identity(const CommandObject& discovery) {
    auto result = discovery.find("result");
    if (result == discovery.end()) {
        return std::unexpected(Error{ErrorCode::ManagementFailed, ErrorOperation::Start});
    }

    auto* values = std::get_if<CommandObject>(&result->second.value);
    CommandObject metadata;
    for (const auto* name : {"name", "appInstanceId", "apiVersion", "pid"}) {
        if (!values || !values->contains(name) || !std::holds_alternative<std::string>(values->at(name).value)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Start});
        }

        metadata.emplace(name, values->at(name));
    }

    return metadata;
}
}

// Only the Manual pump owns sockets, registrations, client memory and the
// in-flight counter. Workers pass owned messages under a short queue lock.
// The poller outlives workers, including wakeups racing shutdown.
struct Service::State {
    Context& context;
    detail::EndpointLease lease;
    osal::Socket listener;
    std::map<std::uint64_t, Client> clients;
    osal::SocketPoller poller;
    Registration incoming;
    CommandObject discovery;
    std::size_t inflight = 0;
    std::mutex mutex;
    std::condition_variable_any ready;
    std::deque<Job> jobs;
    std::deque<Completion> completions;
    std::vector<std::jthread> workers;

    State(Context& owner, osal::SocketPoller io) : context(owner), poller(std::move(io)) {}

    ~State() {
        for (auto& worker : workers) {
            worker.request_stop();
        }
        workers.clear();
        for (auto& [key, client] : clients) {
            (void)poller.remove(client.token);
        }
        if (incoming.value) {
            (void)poller.remove(incoming);
        }
    }

    Result<void> listen(const std::string& endpoint) {
        auto socket = osal::Socket::open(osal::AddressFamily::Local, osal::SocketType::Stream);
        if (!socket) {
            return std::unexpected(transport_error(socket.error(), ErrorOperation::Start));
        }

        auto bound = socket->bind(osal::LocalEndpoint{endpoint});
        if (!bound) {
            return std::unexpected(transport_error(bound.error(), ErrorOperation::Start));
        }

        auto listening = socket->listen(client_limit);
        if (!listening) {
            return std::unexpected(transport_error(listening.error(), ErrorOperation::Start));
        }

        listener = std::move(*socket);
        auto token = poller.add(listener, Events::Readable);
        if (!token) {
            return std::unexpected(transport_error(token.error(), ErrorOperation::Start));
        }

        incoming = *token;
        return {};
    }

    Result<void> start() {
        auto hello = vinc::detail::management_call(context, "control.discover", {}, Clock::now() + management_budget);
        if (!hello) {
            return std::unexpected(wrap_error(ErrorCode::ManagementFailed, ErrorOperation::Start, hello.error()));
        }

        discovery = std::move(*hello);
        auto metadata = identity(discovery);
        if (!metadata) {
            return std::unexpected(metadata.error());
        }

        auto endpoint = lease.reserve(std::get<std::string>(metadata->at("name").value));
        if (!endpoint) {
            return std::unexpected(endpoint.error());
        }

        auto listening = listen(*endpoint);
        if (!listening) {
            return listening;
        }

        // The discover response describes this immutable App generation.
        // All clients must exchange it before submitting work.
        for (std::size_t i = 0; i < worker_count; ++i) {
            workers.emplace_back([this](std::stop_token stop) {
                run(stop);
            });
        }
        metadata->emplace("transport", "local");
        metadata->emplace("endpoint", *endpoint);
        auto json = detail::serialize(*metadata);
        if (json.empty()) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Announce});
        }

        return lease.publish(json);
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::unique_lock lock(mutex);
            ready.wait(lock, stop, [&] {
                return !jobs.empty();
            });
            if (stop.stop_requested()) {
                return;
            }

            auto job = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();

            auto& request = job.request;
            auto reply = vinc::detail::management_call(context, request.method, request.params, job.deadline);
            auto line = detail::respond(request.id, reply ? *reply : vinc::detail::management_failure(reply.error()));

            lock.lock();
            completions.push_back({job.client, {std::move(request.id), std::move(line), Clock::now() + transfer_budget}});
            lock.unlock();
            // The pump also checks for completions on each bounded timeout.
            (void)poller.wake();
        }
    }

    void drop(Registration client) {
        (void)poller.remove(client);
        clients.erase(client.value);
    }

    bool enqueue(Client& client, Output output) {
        if (client.replies.empty() && !poller.modify(client.token, Events::Readable | Events::Writable)) {
            return false;
        }

        client.replies.push_back(std::move(output));
        return true;
    }

    void deliver() {
        std::deque<Completion> batch;
        {
            std::lock_guard lock(mutex);
            batch.swap(completions);
        }
        for (auto& reply : batch) {
            --inflight;
            auto found = clients.find(reply.client.value);
            // A late reply cannot reach a replacement using the same native handle.
            if (found != clients.end() && !enqueue(found->second, std::move(reply.output))) {
                drop(reply.client);
            }
        }
    }

    bool dispatch(Client& client) {
        auto request = detail::parse(client.line);
        if (!request) {
            return true; // Unsupported notification: never invoke any method.
        }

        // One additional rejection may be queued to explain overload. If
        // even this slot is occupied, isolate the client instead of growing.
        if (client.outstanding.size() > per_client) {
            return false;
        }
        const bool full = client.outstanding.size() == per_client;
        if (!client.outstanding.insert(request->id).second) {
            // An error carrying an active ID could be mistaken for the prior
            // operation by a client. Close without executing the duplicate.
            return false;
        }

        auto immediate = [&](const CommandObject& body) {
            auto line = detail::respond(request->id, body);
            return enqueue(client, {std::move(request->id), std::move(line), Clock::now() + transfer_budget});
        };
        if (full) {
            return immediate(detail::reject(-32009, "busy"));
        }
        if (!request->rejection.empty()) {
            return immediate(request->rejection);
        }
        if (request->method == "control.discover") {
            if (!request->params.empty()) {
                return immediate(detail::reject(-32602, "invalid_params"));
            }

            client.discovered = true;
            return immediate(discovery);
        }
        if (!client.discovered) {
            return immediate(detail::reject(-32015, "not_ready"));
        }
        if (inflight >= total_requests) {
            return immediate(detail::reject(-32009, "busy"));
        }

        {
            std::lock_guard lock(mutex);
            jobs.push_back({client.token, std::move(*request), Clock::now() + management_budget});
            ++inflight;
        }
        ready.notify_one();
        return true;
    }

    bool receive(Client& client) {
        std::array<char, read_chunk> buffer;
        auto data = client.stream.try_receive(std::as_writable_bytes(std::span(buffer)));
        if (!data) {
            return data.error().is(osal::ErrorCode::WouldBlock);
        }
        if (data->eof) {
            return false;
        }

        // Deadlines start at the first byte and never slide on partial progress.
        for (char c : std::string_view(buffer.data(), data->bytes)) {
            if (c == '\n') {
                if (!dispatch(client)) {
                    return false;
                }
                client.line.clear();
                client.partial = Deadline::max();
            } else {
                if (client.line.size() == detail::request_bytes) {
                    return false;
                }
                if (client.line.empty()) {
                    client.partial = Clock::now() + transfer_budget;
                }
                client.line += c;
            }
        }

        return true;
    }

    bool flush(Client& client) {
        if (client.replies.empty()) {
            return true;
        }

        auto& output = client.replies.front();
        auto buffer = std::as_bytes(std::span(output.line));
        auto result = client.stream.try_send(buffer.subspan(output.sent));
        if (!result) {
            return result.error().is(osal::ErrorCode::WouldBlock);
        }
        if (!*result) {
            return false;
        }

        output.sent += *result;
        if (output.sent == output.line.size()) {
            client.outstanding.erase(output.id);
            client.replies.pop_front();
            if (client.replies.empty() && !poller.modify(client.token, Events::Readable)) {
                return false;
            }
        }

        return true;
    }

    Result<void> accept() {
        auto stream = listener.try_accept();
        if (!stream) {
            if (stream.error().is(osal::ErrorCode::WouldBlock) ||
                stream.error().is(osal::ErrorCode::ConnectionReset) ||
                stream.error().is(osal::ErrorCode::PeerClosed)) {
                return {};
            }

            return std::unexpected(transport_error(stream.error(), ErrorOperation::Poll));
        }
        if (clients.size() == client_limit) {
            return {}; // Further connections are immediately closed.
        }

        auto token = poller.add(*stream, Events::Readable);
        if (!token) {
            return std::unexpected(transport_error(token.error(), ErrorOperation::Poll));
        }

        auto& client = clients[token->value];
        client.stream = std::move(*stream);
        client.token = *token;
        return {};
    }

    Result<void> poll() {
        deliver();
        std::array<osal::SocketReadyEvent, client_limit + 1> events;
        auto count = poller.wait_until(events, Clock::now() + pump_interval);
        if (!count && !count.error().is(osal::ErrorCode::Timeout)) {
            return std::unexpected(transport_error(count.error(), ErrorOperation::Poll));
        }

        const auto now = Clock::now();
        for (auto it = clients.begin(); it != clients.end();) {
            auto& client = (it++)->second;
            if (client.expired(now)) {
                drop(client.token);
            }
        }
        for (auto& event : std::span(events).first(count.value_or(0))) {
            if (event.registration == incoming) {
                auto accepted = accept();
                if (!accepted) {
                    return accepted;
                }
                continue;
            }
            auto found = clients.find(event.registration.value);
            if (found == clients.end()) {
                continue;
            }

            auto& client = found->second;
            const bool readable = osal::has_event(event.events, Events::Readable);
            const bool writable = osal::has_event(event.events, Events::Writable);
            if ((!readable && !writable) || (writable && !flush(client)) || (readable && !receive(client))) {
                drop(event.registration);
            }
        }

        return {};
    }
};

Service::Service() = default;
Service::~Service() = default;

Result<void> Service::start(Context& context) {
    auto io = osal::SocketPoller::create(client_limit + 1);
    if (!io) {
        return std::unexpected(transport_error(io.error(), ErrorOperation::Start));
    }

    try {
        auto state = std::make_unique<State>(context, std::move(*io));
        auto started = state->start();
        if (!started) {
            return started;
        }

        state_ = std::move(state);
        return {};
    } catch (const std::system_error& error) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Start,
                                     osal::native_error(error.code())});
    } catch (const std::bad_alloc&) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Start});
    }
}

Result<void> Service::poll() {
    return state_->poll();
}

Result<void> Service::stop() {
    if (!state_) {
        return {};
    }

    // Close the listener and wait for all Plugin-owned threads before
    // releasing the lease. It stays guarded through an explicit cleanup.
    auto lease = std::move(state_->lease);
    state_.reset();
    return lease.retire();
}
}
