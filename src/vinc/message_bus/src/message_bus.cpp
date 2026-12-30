#include <vinc/message_bus/detail/dispatch.hpp>
// Module-side Message Bus client: register through the control session, then read/write mapped rings.
// User message objects stay local; shared write loans are explicitly sealed and committed.

#include <vinc/message_bus/detail/topology_protocol.hpp>
#include <vinc/message_bus/detail/diagnostics_protocol.hpp>
#include <vinc/message_bus/detail/connections_protocol.hpp>
#include <vinc/message_bus/detail/summary_protocol.hpp>
#include <vinc/message/detail/framework_access.hpp>
#include <vinc/time.hpp>
#include <condition_variable>
#include <list>
#include <cstring>
#include <map>
#include <mutex>
#ifdef VINC_MESSAGE_BUS_TESTING
#include "bus_test_hooks.hpp"
#endif
#ifdef VINC_DISPATCH_TESTING
#include "dispatch_probe.hpp"
#endif
#ifdef VINC_SHUTDOWN_TESTING
#include "shutdown_test_hooks.hpp"
#endif

namespace vinc::message_bus::detail {
namespace {
Result<std::uint64_t> publication_timestamp() noexcept {
#ifdef VINC_MESSAGE_BUS_TESTING
    return testing::publication_timestamp();
#else
    return vinc::unix_nanoseconds();
#endif
}
}

template <class F> auto guarded(ErrorOperation operation, F&& f) -> decltype(f()) {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, operation));

    } catch (const std::exception&) {
        return std::unexpected(vinc::make_error(ErrorCode::InvalidData, operation));
    }
}

// Share the existing module control session. The module receive dispatcher fills
// responses/topology while caller threads wait; no second reader competes for Socket frames.
using NotificationFlagWriters = std::map<std::uint64_t, std::weak_ptr<NotificationFlagWriter>>;

bool valid_endpoint_name(std::string_view name) {
    return !name.empty() && name.size() <= 24 && std::ranges::all_of(name, [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

// Decode before opening anything. Native names come only from the authenticated
// central, but malformed fields still must not reach the OS namespace.
Result<std::vector<NotificationTarget>> decode_notification_targets(control::Reader& reader) {
    const auto count = reader.u32();
    if (count > maximum_ring_buffer_readers) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
    }
    std::vector<NotificationTarget> result;
    std::uint64_t previous = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        NotificationTarget target{reader.u64(), reader.string()};
        if (target.owner <= previous || !valid_endpoint_name(target.name)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        }
        previous = target.owner;
        result.push_back(std::move(target));
    }
    if (!reader.done()) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
    }
    return result;
}

std::shared_ptr<const NotificationDestinations> prepare_notification_targets(
    NotificationRoutes& routes, const std::vector<NotificationTarget>& targets,
    const std::shared_ptr<NotificationTotals>& totals, NotificationFlagWriters& writers) {
    auto previous = routes.snapshot();
    auto next = std::make_shared<NotificationDestinations>();
    next->reserve(targets.size());
    const auto now = std::chrono::steady_clock::now();
    for (const auto& target : targets) {
        std::shared_ptr<NotificationDestination> destination;
        if (previous) {
            for (const auto& existing : *previous) {
                if (existing->target().owner == target.owner && existing->target().name == target.name) {
                    destination = existing;
                    break;
                }
            }
        }
        if (!destination) {
            auto& weak = writers[target.owner];
            auto writer = weak.lock();
            if (!writer) {
                writer = std::make_shared<NotificationFlagWriter>(target.owner, totals);
                weak = writer;
            }
            destination = std::make_shared<NotificationDestination>(target, totals, std::move(writer));
            destination->reopen(now);
        }
        next->push_back(std::move(destination));
    }
    return next;
}

void install_notification_targets(NotificationRoutes& routes, const std::vector<NotificationTarget>& targets,
                                  const std::shared_ptr<NotificationTotals>& totals, NotificationFlagWriters& writers) {
    routes.replace(prepare_notification_targets(routes, targets, totals, writers));
    // Cover a publication racing route installation, including reused targets.
    routes.notify();
}

// One node is allocated before registration. Splicing it on retirement cannot allocate.
using ReleaseNode = std::list<EndpointRelease>;

// Verify a missing name through the Host dispatcher. A zero subscription
// identifies a Lazy writer and must be paired with its allocation epoch.
struct SourceCheck {
    std::uint64_t subscription;
    std::uint64_t publisher;
    std::string topic;
    Error first_failure;
    std::atomic<bool> confirmed_present{false};
    std::uint64_t writer_epoch = 0;

    SourceCheck(std::uint64_t sub, std::uint64_t pub, const std::string& name, Error failure)
        : subscription(sub), publisher(pub), topic(name), first_failure(failure) {}
};

struct PublisherMappings {
    std::shared_ptr<RingBuffer> ring;
    std::shared_ptr<NamedCounter> counter;
};

// The dispatcher replaces an entire generation. Only the serialized writer
// opens its mappings. Concurrent diagnostics can observe a completed pair.
struct PublicationEpoch {
    explicit PublicationEpoch(Descriptor value) : descriptor(std::move(value)) {}
    const Descriptor descriptor;
    // Installed once by the serialized writer. The dispatcher never reads
    // these fields, and diagnostics only need the ring.
    PublisherMappings mappings;
    std::shared_ptr<SourceCheck> missing;
};

struct LazyPublication {
    explicit LazyPublication(const Descriptor& initial) : registration(initial) {}
    const Descriptor registration;
    // Keep mapping/open/close work outside this lock. Apple libc++ on the
    // supported toolchain lacks the atomic shared_ptr specialization.
    mutable std::mutex mutex;
    std::shared_ptr<PublicationEpoch> current;

    std::shared_ptr<PublicationEpoch> snapshot() const {
        std::lock_guard lock(mutex);
        return current;
    }

    std::shared_ptr<RingBuffer> mapped_ring() const {
        std::lock_guard lock(mutex);
        if (current) {
            return current->mappings.ring;
        }
        return {};
    }

    Result<std::shared_ptr<PublicationEpoch>> prepare(Descriptor descriptor) const {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::Receive};
        const auto active = snapshot();
        if (!matches(descriptor) || (active && descriptor.epoch < active->descriptor.epoch)) {
            return std::unexpected(invalid);
        }

        if (!active || active->descriptor.epoch != descriptor.epoch) {
            return std::make_shared<PublicationEpoch>(std::move(descriptor));
        }

        const auto& previous = active->descriptor;
        if (previous.control != descriptor.control || previous.data != descriptor.data ||
            previous.counter != descriptor.counter) {
            return std::unexpected(invalid);
        }

        return active;
    }

    bool matches(const Descriptor& d) const {
        return d.owner == registration.owner && d.rank == registration.rank &&
               d.schema == registration.schema && d.slots == registration.slots &&
               d.bytes == registration.bytes && d.readers == registration.readers &&
               d.publisher == registration.publisher;
    }
};

// The dispatcher owns updates. Publishers only sample the last applied count.
// Notification routes are per MID and cannot represent callback-free readers.
struct PublisherAudience {
    PublisherAudience(std::uint32_t readers, bool imported) : capacity(readers), revocable(imported) {}

    const std::uint32_t capacity;
    const bool revocable;
    std::unique_ptr<LazyPublication> lazy;
    std::atomic<std::uint32_t> count{0};
    NotificationRoutes routes;

    void notify_publication() const {
#ifdef VINC_DISPATCH_TESTING
        if (testing::drop_next_publication_wake) {
            // Do not credit an unrouted publication as a lost wake.
            const auto destinations = routes.snapshot();
            if (destinations && !destinations->empty()) {
                testing::drop_next_publication_wake = false;
            }
            return;
        }
#endif
        routes.notify(NotificationReason::Publication);
    }
};

// The dispatcher may install a row before subscribe_raw resumes, or update
// it while a reader opens mappings. Never take a reader lock on this path.
struct SubscriptionTopology {
    std::map<std::uint64_t, Attachment> sources;
    std::weak_ptr<SubscriberCore> subscriber;
    // Present before the first Attach, even if subscribe_raw has not resumed.
    std::string dedicated_publisher;

    void invalidate() const;
};

struct Transport {
    struct Pending {
        std::uint16_t operation;
        std::optional<control::Frame> response;
        Allocation allocation;
        std::string dedicated_publisher;
    };

    ControlTransport connection;
    std::shared_ptr<NotificationTotals> notification_totals = std::make_shared<NotificationTotals>();
    // Only the Host receive dispatcher edits the weak directory. The owning
    // references are in the destinations, including in-flight route snapshots.
    NotificationFlagWriters flag_writers;
    NotificationFlagHealth flag_health{notification_totals};
    std::shared_ptr<NotificationFlagMapping> flag_receiver;
    std::atomic<NotificationFlag*> active_flag{nullptr};
    std::atomic<bool> want_flag{false};
    Deadline flag_retry{};
    std::uint64_t flag_request = 0;
    std::uint64_t last_flag_request = 0;
    std::mutex mutex;
    std::condition_variable changed;
    std::uint64_t next_request = 1;
    std::uint64_t retired_query = 0;
    std::atomic<bool> closed{false};
    std::optional<Error> receive_failure;
    std::map<std::uint64_t, Pending> pending;
    std::map<std::uint64_t, SubscriptionTopology> topology;
    std::map<std::uint64_t, std::shared_ptr<PublisherAudience>> audiences;

    std::optional<TopologyReceiveCursor> cursor;
    std::optional<TopologyAck> receipt;
    std::atomic<bool> receipt_pending{false};
    // All staged changes are private to the dispatcher until the final page.
    struct Update {
        std::uint32_t kind;
        std::uint64_t id = 0;
        SourceGroup source{};
        std::vector<std::uint64_t> subscriptions;
        std::vector<NotificationTarget> routes;
        std::string flag_name;
        std::uint32_t subscriber_count = 0;
        std::optional<Descriptor> activation;
    };
    std::vector<Update> staged;

    ReleaseNode queued_releases;
    std::uint64_t released = 0;
    std::uint64_t confirmed = 0;
    std::uint64_t batch_request = 0;
    std::uint64_t batch_end = 0;
    Deadline batch_deadline{};
    std::atomic<bool> releases_pending{false};
    std::list<std::shared_ptr<SourceCheck>> source_checks;
    std::shared_ptr<SourceCheck> checking;
    std::uint64_t check_request = 0;
    std::uint64_t last_check_request = 0;
    Deadline next_check_attempt{};
    std::atomic<bool> checks_pending{false};

    // Caller holds mutex. Dropping the queue entry prevents an old reply
    // from resurrecting a closed subscription. At most one reply is outstanding.
    void forget_checks(std::uint64_t subscription, std::uint64_t publisher = 0) {
        if (!checks_pending.load()) {
            return;
        }
        source_checks.remove_if([&](const auto& check) {
            return check->subscription == subscription && (!publisher || check->publisher == publisher);
        });
        if (checking && checking->subscription == subscription && (!publisher || checking->publisher == publisher)) {
            checking.reset();
            check_request = 0;
            next_check_attempt = {};
        }
        checks_pending.store(!source_checks.empty());
    }

    explicit Transport(ControlTransport transport)
        : connection(std::move(transport)) {
        if (connection.generation) {
            cursor.emplace(connection.generation);
        }
    }

    // Caller holds mutex; closing the session makes an unknown registration result
    // terminal instead of replaying a potentially successful remote mutation.
#ifdef VINC_SHUTDOWN_TESTING
    void fail_locked(std::source_location location = std::source_location::current()) {
        if (!closed) {
            shutdown_test::first_bus_close(location);
        }
#else
    void fail_locked() {
#endif
        closed = true;
        connection.close();
        changed.notify_all();
    }

    // Snapshot once: a concurrent close cannot extend an older caller's fence.
    Result<void> await_release(std::unique_lock<std::mutex>& lock, std::uint64_t ticket, Deadline deadline) {
        if (ticket <= confirmed) {
            return {};
        }

#ifdef VINC_MESSAGE_BUS_TESTING
        if (testing::before_release_wait) {
            testing::before_release_wait();
        }
#endif
        if (!changed.wait_until(lock, deadline, [&] { return closed || confirmed >= ticket; })) {
            return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::CloseRegistration});
        }

        if (confirmed < ticket) {
            return std::unexpected(receive_failure.value_or(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration}));
        }

#ifdef VINC_MESSAGE_BUS_TESTING
        if (testing::after_release_wait) {
            testing::after_release_wait(deadline);
        }
#endif
        return {};
    }

    vinc::Result<control::Bytes> request(std::uint16_t operation, control::Bytes bytes,
                                       Deadline deadline = (Deadline::max)(),
                                       Allocation allocation = Allocation::Eager,
                                       std::string_view dedicated_publisher = {}) {
        std::unique_lock lock(mutex);
        const bool read_only = browsing_operation(operation);
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::Request});
        }

        if (closed) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Request));
        }

        deadline = (std::min)(deadline, std::chrono::steady_clock::now() + config::message_bus_request_timeout);
        auto prior_releases = await_release(lock, released, deadline);
        if (!prior_releases) {
            return std::unexpected(prior_releases.error());
        }

        if (closed) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Request});
        }

        // The release ACK can wake this caller before its deadline but it may resume later.
        // Reject here while the new request still has no ID or remote side effects.
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::Request});
        }

        if (pending.size() >= config::message_bus_pending_requests || next_request == UINT64_MAX) {
            return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::Request));
        }

        const auto id = next_request++;
        pending.emplace(id, Pending{operation, {}, allocation, std::string(dedicated_publisher)});
        // This guard is destroyed before lock. An exception after admission may
        // leave a mutation outcome unknown. Only read-only queries can retire
        // their caller without closing the session.
        struct PendingCleanup {
            Transport& transport;
            std::uint64_t id;
            bool read_only;
            bool settled = false;

            ~PendingCleanup() {
                if (read_only) {
                    // Read replies have no mutation outcome to recover. One watermark
                    // retires old replies without leaking pending capacity after timeout.
                    transport.retired_query = (std::max)(transport.retired_query, id);
                }
                transport.pending.erase(id);
                if (!settled && !read_only) {
                    transport.fail_locked();
                }
#ifdef VINC_MESSAGE_BUS_TESTING
                testing::pending_remaining(transport.pending.size());
#endif
            }
        } cleanup{*this, id, read_only};
#ifdef VINC_MESSAGE_BUS_TESTING
        testing::checkpoint(testing::FaultPoint::RequestSend);
#endif
        auto sent = connection.send({control::Kind::Request, message_bus_domain, operation, id, std::move(bytes)});
        if (!sent) {
            if (read_only && !sent.error().is(control::ErrorCode::Closed)) {
                // Nothing was admitted to the transport, so no late reply is possible.
                cleanup.settled = true;
                return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::Request, sent.error()));
            }

            fail_locked();
            return std::unexpected(vinc::wrap_error(ErrorCode::Closed, ErrorOperation::Request, sent.error()));
        }

        const bool response_received =
            changed.wait_until(lock, deadline, [&] {
                return closed || pending.at(id).response.has_value();
            });
        if (!response_received || closed) {
            if (receive_failure) {
                return std::unexpected(*receive_failure);
            }
            if (!read_only || closed) {
                fail_locked();
            }
            return std::unexpected(vinc::make_error(
                response_received ? ErrorCode::Closed : ErrorCode::Timeout, ErrorOperation::Request));
        }

        auto frame = std::move(*pending.at(id).response);
        auto response = decode_response(frame.payload);
        if (!response) {
            fail_locked();
            return std::unexpected(response.error());
        }
        if (response->failure) {
            // A remote Bus error already belongs to this component; do not wrap it again.
            cleanup.settled = true;
            return std::unexpected(*response->failure);
        }

#ifdef VINC_MESSAGE_BUS_TESTING
        testing::checkpoint(testing::FaultPoint::ResponseCopy);
#endif
        control::Bytes body(response->body.begin(), response->body.end());
        cleanup.settled = true;
        return body;
    }

    std::uint64_t release(ReleaseNode& node, std::uint16_t operation, std::uint64_t id) noexcept {
        std::lock_guard lock(mutex);
        if (operation == Unsubscribe) {
            topology.erase(id);
            forget_checks(id);
        } else {
            forget_checks(0, id);
            audiences.erase(id);
        }

        node.front() = {operation, id};
        queued_releases.splice(queued_releases.end(), node);
        releases_pending.store(true);
        return ++released;
    }

    // Caller holds mutex. Never wait for a reply on the sole receiving thread.
    Result<void> progress_locked(Deadline now) {
        if (closed || !releases_pending.load()) {
            return {};
        }

        if (batch_deadline == Deadline{}) {
            batch_deadline = now + config::message_bus_request_timeout;
        }
        if (now >= batch_deadline) {
            return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::CloseRegistration});
        }
        if (batch_request != 0) {
            return {};
        }
        if (next_request == UINT64_MAX) {
            return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::CloseRegistration});
        }

        const auto count = (std::min<std::size_t>)(queued_releases.size(), maximum_releases_per_batch);
        control::Frame frame{control::Kind::Request, message_bus_domain, ReleaseBatch, next_request};
        control::put_u32(frame.payload, static_cast<std::uint32_t>(count));
        auto end = queued_releases.begin();
        for (std::size_t index = 0; index < count; ++index) {
            control::put_u32(frame.payload, end->operation);
            control::put_u64(frame.payload, end->id);
            ++end;
        }

        auto sent = connection.send(std::move(frame));
        if (!sent) {
            if (sent.error().is(control::ErrorCode::Backpressure)) {
                return {};
            }

            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::CloseRegistration, sent.error()));
        }

        batch_request = next_request++;
        batch_end = confirmed + count;
        queued_releases.erase(queued_releases.begin(), end);
        return {};
    }

    // The front stays in the queue until the reply arrives. A lost reply is
    // safe to retry: the operation only inspects the central registry.
    Result<void> progress_checks_locked(Deadline now) {
        if (source_checks.empty() || now < next_check_attempt) {
            return {};
        }
        if (checking) {
            source_checks.splice(source_checks.end(), source_checks, source_checks.begin());
            checking.reset();
            check_request = 0;
        }
        if (next_request == UINT64_MAX) {
            return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Refresh});
        }

        const auto& next = source_checks.front();
        control::Frame frame{control::Kind::Request, message_bus_domain, CheckSource, next_request, {}};
        auto name = control::put_string(frame.payload, next->topic);
        if (!name) {
            return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::Refresh, name.error()));
        }
        control::put_u64(frame.payload, next->subscription);
        control::put_u64(frame.payload, next->publisher);
        if (next->writer_epoch) {
            control::put_u64(frame.payload, next->writer_epoch);
        }
        auto sent = connection.send(std::move(frame));
        if (!sent) {
            if (sent.error().is(control::ErrorCode::Backpressure)) {
                next_check_attempt = now + config::message_bus_request_timeout;
                return {};
            }
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::Refresh, sent.error()));
        }

        checking = next;
        check_request = next_request++;
        last_check_request = check_request;
        next_check_attempt = now + config::message_bus_request_timeout;
        return {};
    }

    Result<void> apply_check(const control::Frame& frame) {
        auto reply = decode_response(frame.payload);
        if (!reply || !frame.request || frame.request > last_check_request) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        }
        control::Reader reader(reply->body);
        const auto present = reply->failure ? 0u : reader.u32();
        if (!reader.done() || present > 1) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        }
        if (frame.request != check_request) {
            return {};
        }
        if (reply->failure && !reply->failure->is(ErrorCode::CapacityExceeded)) {
            return std::unexpected(*reply->failure);
        }

        if (reply->failure) {
            source_checks.splice(source_checks.end(), source_checks, source_checks.begin());
            next_check_attempt = std::chrono::steady_clock::now() + config::message_bus_request_timeout;
        } else {
            if (present) {
                checking->confirmed_present.store(true);
            }
            if (!checking->writer_epoch) {
                auto& row = topology.at(checking->subscription);
                if (!present) {
                    row.sources.erase(checking->publisher);
                }
                row.invalidate();
            }
            source_checks.pop_front();
            next_check_attempt = {};
        }
        checking.reset();
        check_request = 0;
        checks_pending.store(!source_checks.empty());
        return {};
    }

    Result<void> send_receipt() {
        if (!receipt) {
            return {};
        }
        auto encoded = encode_topology_ack(*receipt);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }
        auto sent = connection.send({control::Kind::Event, message_bus_domain, SyncAck, 0, std::move(*encoded)});
        if (!sent) {
            if (sent.error().is(control::ErrorCode::Backpressure)) {
                return {};
            }
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::Receive, sent.error()));
        }
        receipt.reset();
        receipt_pending.store(false);
        return {};
    }

    // Asynchronous, generation-scoped setup. Never wait on the pump or
    // block the dispatcher that must receive this response.
    void progress_flag_setup(Deadline now) try {
        if (!want_flag.load() || now < flag_retry || active_flag.load()) {
            return;
        }
        flag_retry = now + config::notification_retry_interval;
        if (flag_request) {
            flag_health.failed(connection.generation, {ErrorCode::Timeout, ErrorOperation::PrepareNotificationFlag});
        }
        if (next_request == UINT64_MAX) {
            flag_health.failed(connection.generation, {ErrorCode::ResourceExhausted, ErrorOperation::PrepareNotificationFlag});
            return;
        }

        control::Frame frame{control::Kind::Request, message_bus_domain, PrepareNotificationFlag, next_request, {}};
        control::put_u32(frame.payload, flag_receiver ? 1 : 0);
        auto sent = connection.send(std::move(frame));
        if (!sent) {
            flag_health.failed(connection.generation, wrap_error(ErrorCode::Io, ErrorOperation::PrepareNotificationFlag, sent.error()));
            return;
        }
        flag_request = next_request++;
        last_flag_request = flag_request;
    } catch (const std::bad_alloc&) {
        flag_health.failed(connection.generation, {ErrorCode::ResourceExhausted, ErrorOperation::PrepareNotificationFlag});
    }

    Result<void> receive_flag_setup(const control::Frame& frame) {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::Receive};
        auto reply = decode_response(frame.payload);
        if (!reply || !frame.request || frame.request > last_flag_request) {
            return std::unexpected(invalid);
        }
        if (frame.request != flag_request) {
            return {};
        }
        flag_request = 0;
        if (reply->failure) {
            if (reply->failure->is(ErrorCode::Protocol)) {
                return std::unexpected(invalid);
            }
            flag_health.failed(connection.generation, *reply->failure);
            return {};
        }

        control::Reader reader(reply->body);
        const auto generation = reader.u64();
        auto name = reader.string();
        if (!reader.done() || generation != connection.generation || !valid_endpoint_name(name)) {
            return std::unexpected(invalid);
        }

        if (!flag_receiver) {
            auto opened = NotificationFlagMapping::open(generation, name);
            if (!opened) {
                flag_health.failed(generation, opened.error());
                return {};
            }
            flag_receiver = std::move(*opened);
            flag_retry = {};
        } else {
            if (flag_receiver->name() != name) {
                return std::unexpected(invalid);
            }
            flag_health.recovered();
            active_flag.store(&flag_receiver->flag(), std::memory_order_release);
            want_flag.store(false);
        }
        return {};
    }

    Result<void> progress() {
        if (!releases_pending.load() && !checks_pending.load() && !receipt_pending.load() && !want_flag.load()) {
            return {};
        }

        std::lock_guard lock(mutex);
        auto result = guarded(ErrorOperation::CloseRegistration, [&] {
            const auto now = std::chrono::steady_clock::now();
            auto releases = progress_locked(now);
            if (!releases || closed) {
                return releases;
            }
            auto acknowledged = send_receipt();
            if (!acknowledged) {
                return acknowledged;
            }
            auto checked = progress_checks_locked(now);
            if (checked) {
                progress_flag_setup(now);
            }
            return checked;
        });
        if (!result) {
            receive_failure = result.error();
            fail_locked();
        }

        return result;
    }

    Result<void> wait_for_close(std::uint64_t ticket) {
        const auto deadline = std::chrono::steady_clock::now() + config::message_bus_request_timeout;
        auto started = progress();
        if (!started) {
            return started;
        }

        std::unique_lock lock(mutex);
        return await_release(lock, ticket, deadline);
    }

    Result<void> acknowledge(const control::Frame& frame) {
        auto response = decode_response(frame.payload);
        if (!batch_request || frame.request != batch_request || !response || !response->body.empty()) {
            receive_failure = Error{ErrorCode::Protocol, ErrorOperation::Receive};
        } else if (response->failure) {
            receive_failure = *response->failure;
        } else {
            confirmed = batch_end;
            batch_request = 0;
            batch_deadline = {};
            releases_pending.store(!queued_releases.empty());
            changed.notify_all();
            return {};
        }

        fail_locked();
        return std::unexpected(*receive_failure);
    }

    Result<void> receive(control::Frame frame) {
        std::unique_lock lock(mutex);
#ifdef VINC_SHUTDOWN_TESTING
        shutdown_test::bus_receive(closed, frame);
#endif
        if (closed) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Receive});
        }

        const auto protocol_failure = std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        if (frame.domain != message_bus_domain || !supported_operation(frame.operation)) {
            return protocol_failure;
        }

        control::Reader reader(frame.payload);
        if (frame.kind == control::Kind::Response) {
            if (frame.operation == PrepareNotificationFlag) {
                return receive_flag_setup(frame);
            }
            if (frame.operation == CheckSource) {
                return apply_check(frame);
            }
            if (frame.operation == ReleaseBatch) {
                return acknowledge(frame);
            }

            auto found = pending.find(frame.request);
            if (found == pending.end() && browsing_operation(frame.operation) &&
                frame.request != 0 && frame.request <= retired_query) {
                // Ignore an unclaimed old read-only reply, including duplicates. Its
                // envelope must still be valid; no topology or mutation state is applied.
                if (!decode_response(frame.payload)) {
                    fail_locked();
                    return protocol_failure;
                }
                return {};
            }
            if (found == pending.end() || found->second.operation != frame.operation ||
                found->second.response) {
                fail_locked();
                return protocol_failure;
            }

            auto response = decode_response(frame.payload);
            if (!response) {
                fail_locked();
                return protocol_failure;
            }

            if (!response->failure && (frame.operation == Advertise || frame.operation == ImportSource ||
                                       frame.operation == AdvertiseDedicated)) {
                control::Reader publication_reader(response->body);
                const auto requested_slots = publication_reader.u32();
                auto descriptor = decode_descriptor(publication_reader);
                const auto subscribers = publication_reader.u32();
                auto targets = decode_notification_targets(publication_reader);
                const bool lazy = found->second.allocation == Allocation::Lazy;
                const bool idle = lazy && subscribers == 0;
                const bool empty_mapping = descriptor.control.empty() && descriptor.data.empty() &&
                                           descriptor.counter.empty() && !descriptor.epoch;
                const bool valid_mapping = idle ? (empty_mapping && valid_registration(descriptor)) :
                    (lazy == (descriptor.epoch != 0) && valid_source_descriptor(descriptor));
                if (!requested_slots || requested_slots > maximum_ring_buffer_slots ||
                    !publication_reader.done() || !descriptor.id || !targets || !valid_mapping ||
                    (frame.operation == AdvertiseDedicated && descriptor.readers != 1) ||
                    subscribers > descriptor.readers || targets->size() > subscribers ||
                    audiences.contains(descriptor.id)) {
                    receive_failure = Error{ErrorCode::Protocol, ErrorOperation::Receive};
                    fail_locked();
                    return protocol_failure;
                }
                // Install before waking the caller. A newer delta may already be
                // applied by the time advertise_raw() finishes opening the ring.
                auto audience = std::make_shared<PublisherAudience>(descriptor.readers, frame.operation == ImportSource);
                if (lazy) {
                    audience->lazy = std::make_unique<LazyPublication>(descriptor);
                    if (subscribers) {
                        audience->lazy->current = std::make_shared<PublicationEpoch>(descriptor);
                    }
                }
                audience->count.store(subscribers, std::memory_order_relaxed);
                audiences.emplace(descriptor.id, audience);
                lock.unlock();
                install_notification_targets(audience->routes, *targets, notification_totals, flag_writers);
                lock.lock();
                if (closed) {
                    return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Receive});
                }
            }

            if (!response->failure && (frame.operation == Subscribe || frame.operation == SubscribeRemote ||
                                       frame.operation == ExportSource || frame.operation == SubscribeLoaned)) {
                control::Reader subscription_reader(response->body);
                const auto id = subscription_reader.u64();
                const auto count = subscription_reader.u32();
                const auto& expected = found->second.dedicated_publisher;
                if (!id || count > detail::maximum_attached_publishers || topology.contains(id) ||
                    (frame.operation == SubscribeLoaned && (expected.empty() || count > 1))) {
                    fail_locked();
                    return protocol_failure;
                }

                std::map<std::uint64_t, Attachment> attachments;
                for (std::uint32_t i = 0; i < count; ++i) {
                    auto attachment = decode_attachment(subscription_reader);
                    if (!expected.empty() && (attachment.descriptor.publisher != expected ||
                        attachment.reader != 0 || attachment.descriptor.readers != 1 ||
                        !valid_source_descriptor(attachment.descriptor))) {
                        fail_locked();
                        return protocol_failure;
                    }
                    if (!attachments.emplace(attachment.descriptor.id, std::move(attachment)).second) {
                        fail_locked();
                        return protocol_failure;
                    }
                }

                if (!subscription_reader.done()) {
                    fail_locked();
                    return protocol_failure;
                }
                // Install topology before waking request(): later Attach events must
                // already recognize this subscription even if its caller has not resumed.
                topology.emplace(id, SubscriptionTopology{std::move(attachments), {}, std::move(found->second.dedicated_publisher)});
            }

            found->second.response = std::move(frame);
            changed.notify_all();
            return {};
        }

        if (frame.kind != control::Kind::Event || frame.request) {
            fail_locked();
            return protocol_failure;
        }

        if (frame.operation != SyncPage) {
            return protocol_failure;
        }
        auto page = decode_topology_page(frame.payload);
        if (!page) {
            return std::unexpected(page.error());
        }
        return receive_page(*page, lock);
    }

    Result<void> stage_record(std::uint32_t kind, std::span<const std::byte> body, TopologyMode mode) {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::Receive};
        Update update{};
        update.kind = kind;
        control::Reader reader(body);
        if (kind == Attach) {
            auto group = decode_source_group(body);
            if (!group) {
                return std::unexpected(group.error());
            }
            update.source = std::move(*group);
        } else if (kind == SubscriberCountChanged) {
            update.id = reader.u64();
            update.subscriber_count = reader.u32();
            if (!reader.done()) {
                auto descriptor = decode_descriptor(reader);
                if (!update.subscriber_count || descriptor.id != update.id || !descriptor.epoch ||
                    !valid_source_descriptor(descriptor)) {
                    return std::unexpected(invalid);
                }

                update.activation = std::move(descriptor);
            }
            if (!reader.done() || !update.id || update.subscriber_count > maximum_ring_buffer_readers) {
                return std::unexpected(invalid);
            }
        } else if (kind == NotificationFlagTarget) {
            update.id = reader.u64();
            update.flag_name = reader.string();
            if (!update.id || update.id > max_module_owner || !reader.done() || !valid_endpoint_name(update.flag_name)) {
                return std::unexpected(invalid);
            }
        } else if (kind == NotificationRoutesChanged) {
            update.id = reader.u64();
            auto targets = decode_notification_targets(reader);
            if (!update.id || !targets) {
                return std::unexpected(invalid);
            }
            update.routes = std::move(*targets);
        } else if (kind == Detach || kind == snapshot_cut) {
            update.id = reader.u64();
            if (kind == Detach) {
                const auto count = reader.u32();
                if (!count || count > topology_group_readers) {
                    return std::unexpected(invalid);
                }
                std::uint64_t previous = 0;
                for (std::uint32_t index = 0; index < count; ++index) {
                    const auto subscription = reader.u64();
                    if (subscription <= previous) {
                        return std::unexpected(invalid);
                    }
                    update.subscriptions.push_back(subscription);
                    previous = subscription;
                }
            }
            if (!update.id || !reader.done() ||
                (kind == snapshot_cut && (mode != TopologyMode::Snapshot || !staged.empty())) ||
                (kind == Detach && mode == TopologyMode::Snapshot)) {
                return std::unexpected(invalid);
            }
        } else {
            return std::unexpected(invalid);
        }
        staged.push_back(std::move(update));
        return {};
    }

    Result<void> commit_topology(TopologyMode mode, std::unique_lock<std::mutex>& lock) {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::Receive};
        const bool snapshot = mode == TopologyMode::Snapshot;
        if (snapshot && (staged.empty() || staged.front().kind != snapshot_cut)) {
            return std::unexpected(invalid);
        }
        const auto cut = snapshot ? staged.front().id : UINT64_MAX;
        using Sources = std::map<std::uint64_t, Attachment>;
        std::map<std::uint64_t, Sources> changes;
        std::map<std::uint64_t, std::vector<NotificationTarget>> destinations;
        std::map<std::uint64_t, std::string> flags;
        std::map<std::uint64_t, std::uint32_t> counts;
        std::map<std::uint64_t, std::shared_ptr<PublicationEpoch>> epochs;
        if (snapshot) {
            for (const auto& [id, _] : topology) {
                if (id <= cut) {
                    changes.try_emplace(id);
                }
            }
        }
        // Delta transactions copy only touched subscription rows. No mutation
        // becomes visible before every record has passed validation.
        auto editable = [&](auto sub) -> Sources& {
            auto [row, inserted] = changes.try_emplace(sub->first);
            if (inserted && !snapshot) {
                row->second = sub->second.sources;
            }
            return row->second;
        };
        for (auto& update : staged) {
            if (update.kind == Attach) {
                const auto& publisher = update.source.publisher;
                if (publisher.id > cut) {
                    return std::unexpected(invalid);
                }
                for (const auto& reader : update.source.readers) {
                    if (reader.subscription > cut) {
                        return std::unexpected(invalid);
                    }
                    auto sub = topology.find(reader.subscription);
                    if (sub != topology.end()) {
                        auto& row = editable(sub);
                        const auto& expected = sub->second.dedicated_publisher;
                        if (!expected.empty() && (expected != publisher.publisher || publisher.readers != 1 || !row.empty())) {
                            return std::unexpected(invalid);
                        }
                        if (row.size() >= maximum_attached_publishers ||
                            !row.emplace(publisher.id, Attachment{publisher, reader.index, reader.floor}).second) {
                            return std::unexpected(invalid);
                        }
                    }
                }
            } else if (update.kind == Detach) {
                for (auto id : update.subscriptions) {
                    auto sub = topology.find(id);
                    if (sub != topology.end()) {
                        editable(sub).erase(update.id);
                    }
                }
            } else if (update.kind == SubscriberCountChanged) {
                if (update.id > cut || (snapshot && counts.contains(update.id))) {
                    return std::unexpected(invalid);
                }
                const auto audience = audiences.find(update.id);
                if (audience != audiences.end() && update.subscriber_count > audience->second->capacity) {
                    return std::unexpected(invalid);
                }
                if (audience != audiences.end()) {
                    const auto& lazy = audience->second->lazy;
                    if (bool(lazy && update.subscriber_count) != update.activation.has_value()) {
                        return std::unexpected(invalid);
                    }

                    if (update.activation) {
                        auto prepared = lazy->prepare(std::move(*update.activation));
                        if (!prepared) {
                            return std::unexpected(prepared.error());
                        }

                        epochs[update.id] = std::move(*prepared);
                    } else if (lazy) {
                        epochs[update.id].reset();
                    }
                }
                counts[update.id] = update.subscriber_count;
            } else if (update.kind == NotificationFlagTarget) {
                auto [it, added] = flags.try_emplace(update.id, std::move(update.flag_name));
                if (!added && it->second != update.flag_name) {
                    return std::unexpected(invalid);
                }
            } else if (update.kind == NotificationRoutesChanged) {
                if (update.id > cut || (snapshot && destinations.contains(update.id))) {
                    return std::unexpected(invalid);
                }
                destinations[update.id] = std::move(update.routes);
            }
        }

        if (snapshot) {
            for (const auto& [id, audience] : audiences) {
                if (id > cut) {
                    continue;
                }

                // The last subscriber can revoke an import before its service
                // releases the handle. Such a source is absent from the central
                // snapshot. Missing only half of a live row is still invalid.
                if (audience->revocable && !counts.contains(id) && !destinations.contains(id)) {
                    counts.emplace(id, 0);
                    destinations.try_emplace(id);
                    continue;
                }

                if (!counts.contains(id) || !destinations.contains(id) || destinations.at(id).size() > counts.at(id)) {
                    return std::unexpected(invalid);
                }
            }
        }

        using Prepared = std::pair<std::shared_ptr<PublisherAudience>, std::shared_ptr<const NotificationDestinations>>;
        std::map<std::uint64_t, Prepared> prepared;
        for (auto& [id, targets] : destinations) {
            auto existing = audiences.find(id);
            if (existing != audiences.end()) {
                prepared.emplace(id, Prepared{existing->second, {}});
            }
        }
        lock.unlock();
        for (auto& [id, route] : prepared) {
            route.second = prepare_notification_targets(route.first->routes, destinations.at(id),
                                                        notification_totals, flag_writers);
        }
        for (auto& [id, name] : flags) {
            auto target = flag_writers.find(id);
            if (target == flag_writers.end()) {
                continue;
            }
            if (auto writer = target->second.lock()) {
                auto installed = writer->install(std::move(name));
                if (!installed) {
                    lock.lock();
                    return installed;
                }
            }
        }
        lock.lock();
        if (closed) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Receive});
        }

        for (auto& [id, row] : changes) {
            auto current = topology.find(id);
            if (current != topology.end()) {
                current->second.sources.swap(row);
                current->second.invalidate();
                for (const auto& [publisher, _] : row) {
                    if (!current->second.sources.contains(publisher)) {
                        forget_checks(id, publisher);
                    }
                }
            }
        }
        for (auto& [id, route] : prepared) {
            if (audiences.contains(id)) {
                route.first->routes.replace(std::move(route.second));
            } else {
                route.first.reset();
            }
        }
        for (auto& [id, epoch] : epochs) {
            auto audience = audiences.find(id);
            if (audience != audiences.end()) {
                auto& lazy = *audience->second->lazy;
                if (lazy.snapshot() != epoch) {
                    forget_checks(0, id);
                    std::lock_guard swap_lock(lazy.mutex);
                    lazy.current.swap(epoch);
                }
            }
        }
        for (const auto& [id, count] : counts) {
            const auto audience = audiences.find(id);
            if (audience != audiences.end()) {
                audience->second->count.store(count, std::memory_order_relaxed);
            }
        }
        lock.unlock();
        epochs.clear(); // Drop retired mappings outside the transport mutex.
        for (auto& [_, route] : prepared) {
            if (route.first) {
                route.first->routes.notify();
            }
        }
        lock.lock();
        std::vector<Update>{}.swap(staged);
        return {};
    }

    Result<void> receive_page(const TopologyPage& page, std::unique_lock<std::mutex>& lock) {
        if (!cursor) {
            cursor.emplace(page.id.generation);
        }
        const auto action = cursor->classify(page);
        if (action == PageAction::IgnoreOld) {
            return {};
        }
        auto outcome = page.final ? TopologyReceipt::Applied : TopologyReceipt::Staged;
        if (action == PageAction::RequestSnapshot) {
            outcome = TopologyReceipt::Resync;
        } else if (action != PageAction::RepeatReceipt) {
            if (!page.id.index) {
                staged.clear();
            }
            auto decoded = visit_topology_records(page.records, [&](auto kind, auto body) {
                return stage_record(kind, body, page.mode);
            });
            if (!decoded) {
                return decoded;
            }
            if (action == PageAction::Commit) {
                auto committed = commit_topology(page.mode, lock);
                if (!committed) {
                    return committed;
                }
            }
            cursor->accept(page);
        }
        receipt = TopologyAck{page.id, outcome};
        receipt_pending.store(true);
        return send_receipt();
    }
};

// A successful RPC is not yet an owned Publisher/Subscriber. Until handoff,
// release a validated identity, or close the session if the reply is untrusted.
// The enclosing Client keeps Transport alive; this guard itself never allocates.
struct RegistrationCleanup {
    Transport& transport;
    ReleaseNode& node;
    std::uint16_t operation;
    std::uint64_t id = 0;
    bool done = false;

    ~RegistrationCleanup() {
        if (done) {
            return;
        }

        if (id) {
            transport.release(node, operation, id);
        } else {
            std::lock_guard lock(transport.mutex);
            transport.fail_locked();
        }
    }
};

// A loan pins the exact mapping that issued its slot. It must not borrow a
// replacement mapping from PublisherCore during rollback or commit.
struct LoanCore {
    std::shared_ptr<RingBuffer> ring_buffer;
    std::shared_ptr<NamedCounter> counter;
    Reservation reservation;
    message::detail::Binding binding;
    std::atomic<bool> active{true};
};

// The operation mutex prevents overlapping writer operations within this process.
// Shared atomics separately protect the cross-process reader/writer boundary.
struct PublisherCore {
    ReleaseNode release_node{1};
    std::shared_ptr<Transport> transport;
    std::uint64_t id = 0;
    PublisherMappings mappings;
    std::string topic;
    std::shared_ptr<PublisherAudience> audience;
    std::uint32_t requested = 0;
    ReaderWait reader_wait;
    std::mutex operation;
    std::atomic<bool> closed{false};
    std::shared_ptr<LoanCore> outstanding;
};

// The caller publishes the mapping pair only after both opens succeed.
vinc::Result<void> attach_publisher_resources(PublisherMappings& mappings, const Descriptor& descriptor) {
    auto ring_buffer = RingBuffer::open(descriptor, true);
    if (!ring_buffer) {
        return std::unexpected(ring_buffer.error());
    }

    mappings.ring = std::move(*ring_buffer);
#ifdef VINC_MESSAGE_BUS_TESTING
    testing::checkpoint(testing::FaultPoint::CounterOpen);
#endif
    auto counter = NamedCounter::open(descriptor.counter);
    if (!counter) {
        return std::unexpected(counter.error());
    }

    mappings.counter = std::move(*counter);
    return {};
}

bool missing_shared_name(const Error& error);

// A deferred first open can race a retirement page. Reuse the bounded
// background check; no data operation waits for the control round trip.
Result<void> defer_missing_mapping(PublisherCore& publisher, PublicationEpoch& epoch, Error failure) {
    if (epoch.missing) {
        return std::unexpected(epoch.missing->first_failure);
    }

    auto check = std::make_shared<SourceCheck>(0, publisher.id, publisher.topic, failure);
    check->writer_epoch = epoch.descriptor.epoch;
    auto& transport = *publisher.transport;
    std::lock_guard lock(transport.mutex);
    if (transport.closed) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Refresh});
    }
    if (publisher.audience->lazy->snapshot().get() != &epoch) {
        return {};
    }

    transport.source_checks.push_back(check);
    epoch.missing = std::move(check);
    transport.checks_pending.store(true);
    return {};
}

// Empty views mean idle or a transition. The writer holds its operation
// mutex, never the transport mutex, while opening native objects.
Result<PublisherMappings> writer_views(PublisherCore& publisher) {
    const auto& lazy = publisher.audience->lazy;
    if (!lazy) {
        return publisher.mappings;
    }

    auto epoch = lazy->snapshot();
    if (!epoch) {
        return PublisherMappings{};
    }

    if (!epoch->mappings.ring) {
        if (epoch->missing && !epoch->missing->confirmed_present.load()) {
            return PublisherMappings{};
        }

        PublisherMappings mapped;
        auto opened = attach_publisher_resources(mapped, epoch->descriptor);
        if (!opened) {
            const auto& error = opened.error();
            if (error.is(ErrorCode::Closed) || lazy->snapshot() != epoch) {
                return PublisherMappings{};
            }
            if (!missing_shared_name(error)) {
                return std::unexpected(error);
            }

            auto deferred = defer_missing_mapping(publisher, *epoch, error);
            if (!deferred) {
                return std::unexpected(deferred.error());
            }

            return PublisherMappings{};
        }
        epoch->missing.reset();
        std::lock_guard lock(lazy->mutex);
        epoch->mappings = std::move(mapped);
    }
    if (!epoch->mappings.ring->alive()) {
        return PublisherMappings{};
    }

    return epoch->mappings;
}

PublishStatus skipped(const PublisherCore& publisher) {
    return publisher.audience->count.load() ? PublishStatus::NotReady : PublishStatus::NoSubscribers;
}

struct SubscriberCore {
    ReleaseNode release_node{1};
    enum class SourceState { Changed, Refreshing, Current };
    std::atomic<SourceState> source_state{SourceState::Changed};

    struct Source {
        Source(const Attachment& origin, std::shared_ptr<RingBuffer> ring)
            : attachment(origin), ring_buffer(std::move(ring)), cursor(origin.floor) {}

        Attachment attachment;
        std::shared_ptr<RingBuffer> ring_buffer;
        // Only the operation owner advances this. A concurrent scheduling
        // check needs the number alone and never accesses the payload.
        std::atomic<std::uint64_t> cursor;
        PublisherLoss losses;
    };

    std::shared_ptr<Transport> transport;
    std::uint64_t id = 0;
    std::uint64_t schema = 0;
    std::string topic;
    bool export_only = false;
    bool loaned = false;
    bool remote = false;
    std::mutex operation;
    // Under operation. Admission is serialized, but user code never owns this mutex.
    bool borrowed = false;
    bool retirement_deferred = false;
    std::atomic<bool> closed{false};
    // Writers hold operation first. Statistics and scheduling both use this
    // lock to pin membership. Neither competes for read admission.
    // A steady read without a gap or size rejection needs no statistics lock.
    std::mutex statistics;
    std::map<std::uint64_t, Source> sources;
    std::map<std::uint64_t, std::shared_ptr<SourceCheck>> missing;
    SubscriberStats losses;
    std::uint64_t max_message_bytes = 0;

    void record_gap(Source& source, std::uint64_t skipped_to) {
        const auto count = skipped_to - source.cursor.load(std::memory_order_relaxed);
        {
            std::lock_guard lock(statistics);
            ++source.losses.overwrite_events;
            source.losses.lost_messages += count;
            ++losses.overwrite_events;
            losses.lost_messages += count;
        }

        // Only the operation owner writes these counters. Central sampling
        // remains independent of the coherent local snapshot.
        auto& shared = source.ring_buffer->reader(source.attachment.reader);
        shared_store(shared.lost_messages, source.losses.lost_messages);
        shared_store(shared.overwrite_events, source.losses.overwrite_events);
        source.cursor.store(skipped_to, std::memory_order_relaxed);
    }
};

void SubscriptionTopology::invalidate() const {
    if (auto core = subscriber.lock()) {
        core->source_state.store(SubscriberCore::SourceState::Changed);
    }
}

class MessageAccess {
public:
    static void metadata(BaseMessage& message, const ReadLease& lease) {
        message._topic_name = lease.topic;
        message._publisher_name = lease.publisher;
        message._message_timestamp = lease.timestamp;
        message._message_monotonic_timestamp = lease.monotonic_timestamp;
        message._topic_count = lease.count;
        message._publisher_instance = lease.instance;
    }

    static void metadata(BaseMessage& message, const std::string& topic, const Descriptor& publisher,
                         const Metadata& metadata) {
        message._topic_name = topic;
        message._publisher_name = publisher.publisher;
        message._message_timestamp = metadata.timestamp;
        message._message_monotonic_timestamp = metadata.monotonic_timestamp;
        message._topic_count = metadata.count;
        message._publisher_instance = publisher.id;
    }
};

vinc::Result<LoanBinding> borrow(const std::shared_ptr<PublisherCore>& publisher,
                           const message::detail::Schema& schema) {
    return guarded(ErrorOperation::Borrow, [&]() -> vinc::Result<LoanBinding> {
        if (!publisher) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Borrow));
        }

        std::unique_lock lock(publisher->operation, std::try_to_lock);
        if (!lock.owns_lock()) {
            return std::unexpected(vinc::make_error(ErrorCode::OperationInProgress, ErrorOperation::Borrow));
        }

        if (publisher->closed.load()) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Borrow));
        }

        if (publisher->outstanding) {
            return std::unexpected(vinc::make_error(ErrorCode::OutstandingLoan, ErrorOperation::Borrow));
        }

        auto views = writer_views(*publisher);
        if (!views) {
            return std::unexpected(views.error());
        }
        if (!views->ring) {
            return LoanBinding{{}, {}, skipped(*publisher)};
        }

        auto loan = std::make_shared<LoanCore>();
        loan->ring_buffer = std::move(views->ring);
        loan->counter = std::move(views->counter);
        auto acquired = loan->ring_buffer->reserve(publisher->closed, publisher->reader_wait);
        if (!acquired) {
            if (publisher->audience->lazy && acquired.error().is(ErrorCode::Closed) && !publisher->closed) {
                return LoanBinding{{}, {}, skipped(*publisher)};
            }

            return std::unexpected(acquired.error());
        }

        const auto& reservation = *acquired;
        if (!reservation) {
            return LoanBinding{{}, {}, PublishStatus::ReaderTimeout};
        }

        loan->reservation = *reservation;
        auto binding = message::detail::FrameworkAccess::borrow_record(
            schema, reservation->bytes, loan->ring_buffer, loan->ring_buffer->descriptor.bytes);
        if (!binding) {
            loan->ring_buffer->abandon(*reservation);
            return std::unexpected(storage_error(binding.error(), ErrorOperation::Borrow));
        }

        loan->binding = *binding;
        publisher->outstanding = loan;
        return LoanBinding{std::move(loan), std::move(*binding)};
    });
}

void abandon(const std::shared_ptr<LoanCore>& loan) noexcept {
    if (loan && loan->active.exchange(false)) {
        message::detail::release_message(loan->binding.state);
    }
    // Intentionally retain Publisher::outstanding. Dropping a loan is a misuse,
    // not an implicit cancellation that makes another borrow possible.
}

bool usable(const std::shared_ptr<LoanCore>& loan) noexcept {
    // Retirement ends publication rights, not access to already borrowed bytes.
    return loan && loan->active.load();
}

void construction_failed(const std::shared_ptr<PublisherCore>& publisher,
                         const std::shared_ptr<LoanCore>& loan) noexcept {
    if (!publisher || !loan) {
        return;
    }

    std::lock_guard lock(publisher->operation);
    if (publisher->outstanding == loan) {
        abandon(loan);
        loan->ring_buffer->abandon(loan->reservation);
        publisher->outstanding.reset();
    }
}

Result<void> reject_retired_loan(PublisherCore& publisher, const std::shared_ptr<LoanCore>& loan) {
    abandon(loan);
    loan->ring_buffer->abandon(loan->reservation);
    publisher.outstanding.reset();
    return std::unexpected(Error{ErrorCode::InvalidLoan, ErrorOperation::Commit});
}

// Only a matching outstanding loan can be committed. Seal revokes writable field
// access, then timestamp/count are assigned immediately before ring buffer publication.
vinc::Result<void> commit(const std::shared_ptr<PublisherCore>& publisher, const std::shared_ptr<LoanCore>& loan,
                    message::detail::Binding binding) {
    auto result = guarded(ErrorOperation::Commit, [&]() -> vinc::Result<void> {
        if (!publisher) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Commit));
        }

        std::unique_lock lock(publisher->operation, std::try_to_lock);
        if (!lock.owns_lock()) {
            return std::unexpected(vinc::make_error(ErrorCode::OperationInProgress, ErrorOperation::Commit));
        }

        if (publisher->closed.load()) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Commit));
        }

        if (!loan || publisher->outstanding != loan || !usable(loan) ||
            binding.state != loan->binding.state || binding.handle != loan->binding.handle) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidLoan, ErrorOperation::Commit));
        }

        if (!loan->ring_buffer->alive()) {
            return reject_retired_loan(*publisher, loan);
        }

        auto image = message::detail::seal_binding(binding);
        if (!image) {
            return std::unexpected(storage_error(image.error(), ErrorOperation::Commit));
        }

        const auto timestamp = publication_timestamp();
        if (!timestamp) {
            loan->active.store(false);
            return std::unexpected(wrap_error(ErrorCode::TimestampUnavailable, ErrorOperation::Commit,
                                              timestamp.error()));
        }

        const auto monotonic_timestamp = osal::monotonic_nanoseconds();
        auto published = loan->ring_buffer->publish_counted(loan->reservation, image->bytes().size(),
                                                            *timestamp, monotonic_timestamp, *loan->counter);
        loan->active.store(false);
        if (!published && publisher->audience->lazy && published.error().is(ErrorCode::Closed)) {
            return reject_retired_loan(*publisher, loan);
        }
        if (published) {
            publisher->outstanding.reset();
        }

        return published;
    });
    if (result) {
        publisher->audience->notify_publication();
    }
    return result;
}

// Copied publication has no user-visible loan: reserve, render into shared storage,
// then publish. Rollback abandons an unpublished reservation when an intermediate step fails.
Result<PublishStatus> push(const std::shared_ptr<PublisherCore>& publisher, message::detail::Binding binding) {
    auto result = guarded(ErrorOperation::Push, [&]() -> Result<PublishStatus> {
        if (!publisher) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Push));
        }

        std::unique_lock lock(publisher->operation, std::try_to_lock);
        if (!lock.owns_lock()) {
            return std::unexpected(vinc::make_error(ErrorCode::OperationInProgress, ErrorOperation::Push));
        }

        if (publisher->closed.load()) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Push));
        }

        if (publisher->outstanding) {
            return std::unexpected(vinc::make_error(ErrorCode::OutstandingLoan, ErrorOperation::Push));
        }

        auto usage = message::detail::usage(binding.state);
        if (!usage) {
            return std::unexpected(storage_error(usage.error(), ErrorOperation::Push));
        }

        const auto& lazy = publisher->audience->lazy;
        const auto capacity = lazy ? lazy->registration.bytes : publisher->mappings.ring->descriptor.bytes;
        if (usage->compact_bytes > capacity) {
            return std::unexpected(
                vinc::make_error(ErrorCode::CapacityExceeded, ErrorOperation::Push));
        }

        auto views = writer_views(*publisher);
        if (!views) {
            return std::unexpected(views.error());
        }
        if (!views->ring) {
            return skipped(*publisher);
        }

        const auto& ring = views->ring;
        auto acquired = ring->reserve(publisher->closed, publisher->reader_wait);
        if (!acquired) {
            if (lazy && acquired.error().is(ErrorCode::Closed) && !publisher->closed) {
                return skipped(*publisher);
            }

            return std::unexpected(acquired.error());
        }

        const auto& reservation = *acquired;
        if (!reservation) {
            return PublishStatus::ReaderTimeout;
        }

        struct Rollback {
            std::shared_ptr<RingBuffer> ring_buffer;
            Reservation reservation;
            bool done = false;
            ~Rollback() {
                if (!done) {
                    ring_buffer->abandon(reservation);
                }
            }
        } rollback{ring, *reservation};
        auto image = message::detail::publish_binding(binding, reservation->bytes, ring);
        if (!image) {
            return std::unexpected(storage_error(image.error(), ErrorOperation::Push));
        }

        const auto timestamp = publication_timestamp();
        if (!timestamp) {
            return std::unexpected(wrap_error(ErrorCode::TimestampUnavailable, ErrorOperation::Push,
                                              timestamp.error()));
        }

        const auto monotonic_timestamp = osal::monotonic_nanoseconds();
        auto published = ring->publish_counted(*reservation, image->bytes().size(), *timestamp,
                                               monotonic_timestamp, *views->counter);
        if (!published) {
            if (lazy && published.error().is(ErrorCode::Closed)) {
                return skipped(*publisher);
            }

            return std::unexpected(published.error());
        }

        rollback.done = true;
        return PublishStatus::Published;
    });
    if (result && *result == PublishStatus::Published) {
        publisher->audience->notify_publication();
    }
    return result;
}

std::uint64_t retire_ticket(const std::shared_ptr<PublisherCore>& publisher) noexcept {
    if (!publisher || publisher->closed.exchange(true)) {
        return 0;
    }

    if (publisher->mappings.ring) {
        publisher->mappings.ring->retire();
    }
    std::lock_guard lock(publisher->operation);
    abandon(publisher->outstanding);
    if (publisher->outstanding) {
        publisher->outstanding->ring_buffer.reset();
    }

    publisher->outstanding.reset();
    return publisher->transport->release(publisher->release_node, ClosePublisher, publisher->id);
}

void retire(const std::shared_ptr<PublisherCore>& publisher) noexcept {
    retire_ticket(publisher);
}

Result<void> close_confirmed(const std::shared_ptr<PublisherCore>& publisher) {
    const auto ticket = retire_ticket(publisher);
    if (!ticket) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration});
    }

    return publisher->transport->wait_for_close(ticket);
}

// Called once with admission closed and operation held. Central may recycle the
// reader as soon as it receives Unsubscribe, so no protected slot can remain.
std::uint64_t release_subscriber(const std::shared_ptr<SubscriberCore>& subscriber) noexcept {
#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::during_subscriber_retire) {
        testing::during_subscriber_retire();
    }
#endif
    {
        std::lock_guard stats_lock(subscriber->statistics);
        subscriber->sources.clear();
    }

    return subscriber->transport->release(subscriber->release_node, Unsubscribe, subscriber->id);
}

std::uint64_t retire_ticket(const std::shared_ptr<SubscriberCore>& subscriber) noexcept {
    if (!subscriber || subscriber->closed.exchange(true)) {
        return 0;
    }

    std::lock_guard lock(subscriber->operation);
    if (subscriber->borrowed) {
        subscriber->retirement_deferred = true;
        return 0;
    }

    return release_subscriber(subscriber);
}

ReadLease::~ReadLease() {
    finish();
}

void ReadLease::finish() noexcept {
    if (!ring) {
        return;
    }

    // A binding can finish early. Keep the mapping alive through unprotect
    // and disarm the destructor before the subscriber can take another loan.
    auto pinned = std::move(ring);
    // Failed validation owns only the ring pin. Admission still holds operation.
    if (!subscriber) {
        pinned->unprotect(reader);
        return;
    }

    message::detail::FrameworkAccess::revoke_read(access);
    pinned->unprotect(reader);
    std::lock_guard lock(subscriber->operation);
    subscriber->borrowed = false;
    if (subscriber->retirement_deferred) {
        release_subscriber(subscriber);
    }
}

Result<void> close_loaned(std::shared_ptr<SubscriberCore>& handle) {
    if (!handle) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration});
    }

    std::unique_lock lock(handle->operation);
#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::before_loan_close) {
        testing::before_loan_close();
    }
#endif
    if (handle->borrowed) {
        return std::unexpected(Error{ErrorCode::OperationInProgress, ErrorOperation::CloseRegistration});
    }

    if (handle->closed.exchange(true)) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration});
    }

    auto subscriber = std::move(handle);
    const auto ticket = release_subscriber(subscriber);
    lock.unlock();
    if (!ticket) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration});
    }

    return subscriber->transport->wait_for_close(ticket);
}

void retire(const std::shared_ptr<SubscriberCore>& subscriber) noexcept {
    retire_ticket(subscriber);
}

Result<void> close_confirmed(const std::shared_ptr<SubscriberCore>& subscriber) {
    const auto ticket = retire_ticket(subscriber);
    if (!ticket) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::CloseRegistration});
    }

    return subscriber->transport->wait_for_close(ticket);
}

std::uint32_t subscriber_count(const std::shared_ptr<PublisherCore>& publisher) noexcept {
    if (!publisher || publisher->closed.load()) {
        return 0;
    }

    return publisher->audience->count.load(std::memory_order_relaxed);
}

PublisherStats stats(const std::shared_ptr<PublisherCore>& publisher) {
    if (!publisher) {
        return {};
    }
    const auto& lazy = publisher->audience->lazy;
    if (!lazy) {
        return publisher->mappings.ring->stats(publisher->requested);
    }

    if (auto ring = lazy->mapped_ring()) {
        return ring->stats(publisher->requested);
    }

    auto epoch = lazy->snapshot();
    auto result = idle_stats(publisher->requested, lazy->registration.bytes);
    if (epoch) {
        const auto& d = epoch->descriptor;
        result.shared_bytes = RingBuffer::control_bytes(d.slots, d.readers) + d.slots * RingBuffer::slot_stride(d.bytes);
    }
    return result;
}

bool missing_shared_name(const Error& error) {
    if (!error.is_operation(ErrorOperation::OpenControl) && !error.is_operation(ErrorOperation::OpenPayload) &&
        !error.is_operation(ErrorOperation::OpenCounter)) {
        return false;
    }
    const auto causes = error.causes();
    return !causes.empty() && causes.back().domain == ErrorDomain::Osal &&
           causes.back().code == static_cast<std::int32_t>(osal::ErrorCode::NotFound);
}

// Caller holds SubscriberCore::operation. Snapshot topology under the transport
// mutex, then release it before opening OS mappings so receive/heartbeat can progress.
vinc::Result<void> refresh(SubscriberCore& subscriber) {
#ifdef VINC_MESSAGE_BUS_TESTING
    testing::subscriber_refreshed = true;
#endif
    // The operation owner can reuse its mappings until the dispatcher
    // invalidates this exact subscription. Never cache a session failure.
    if (subscriber.source_state.load() == SubscriberCore::SourceState::Current && !subscriber.transport->closed) {
        return {};
    }

    std::map<std::uint64_t, Attachment> topology;
    {
        std::lock_guard lock(subscriber.transport->mutex);
        if (subscriber.transport->closed) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Refresh));
        }

        auto subscription = subscriber.transport->topology.find(subscriber.id);
        if (subscription == subscriber.transport->topology.end()) {
            return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Refresh));
        }
        topology = subscription->second.sources;
        subscriber.source_state.store(SubscriberCore::SourceState::Refreshing);
    }

#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::after_source_snapshot) {
        testing::after_source_snapshot();
    }
#endif
    bool complete = true;
    for (auto it = subscriber.sources.begin(); it != subscriber.sources.end();) {
        if (!topology.contains(it->first)) {
            std::lock_guard lock(subscriber.statistics);
            it = subscriber.sources.erase(it);
        } else {
            ++it;
        }
    }

    std::erase_if(subscriber.missing, [&](const auto& entry) {
        return !topology.contains(entry.first);
    });
    for (auto& [id, attachment] : topology) {
        if (subscriber.sources.contains(id)) {
            continue;
        }

        if (attachment.descriptor.schema != subscriber.schema ||
            attachment.reader >= attachment.descriptor.readers) {
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Refresh));
        }

        const auto pending = subscriber.missing.find(id);
        if (pending != subscriber.missing.end() && !pending->second->confirmed_present.load()) {
            continue;
        }

        auto ring_buffer = RingBuffer::open(attachment.descriptor, false);
        if (!ring_buffer) {
            std::lock_guard lock(subscriber.transport->mutex);
            auto subscription = subscriber.transport->topology.find(subscriber.id);
            if (subscription == subscriber.transport->topology.end() || !subscription->second.sources.contains(id) ||
                ring_buffer.error().is(ErrorCode::Closed)) {
                complete = false;
                continue;
            }

            if (!missing_shared_name(ring_buffer.error())) {
                return std::unexpected(ring_buffer.error());
            }
            if (pending != subscriber.missing.end()) {
                return std::unexpected(pending->second->first_failure);
            }

            auto check = std::make_shared<SourceCheck>(subscriber.id, id, subscriber.topic, ring_buffer.error());
            // Insert locally first. An allocation failure in either container
            // must leave the next read able to schedule the check again.
            auto inserted = subscriber.missing.emplace(id, check).first;
            try {
                subscriber.transport->source_checks.push_back(std::move(check));
            } catch (const std::bad_alloc&) {
                subscriber.missing.erase(inserted);
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Refresh});
            }
            subscriber.transport->checks_pending.store(true);
            continue;
        }

        subscriber.missing.erase(id);
        std::lock_guard lock(subscriber.statistics);
        subscriber.sources.try_emplace(id, attachment, std::move(*ring_buffer));
    }

    // A concurrent Attach, Detach or CheckSource reply wins over this
    // snapshot. While confirmation is outstanding the dispatcher owns retry.
    if (complete) {
        auto refreshing = SubscriberCore::SourceState::Refreshing;
        subscriber.source_state.compare_exchange_strong(refreshing, SubscriberCore::SourceState::Current);
    }
    return {};
}

namespace {
// The caller keeps the operation lock through boundary capture or cursor advancement.
Result<std::unique_lock<std::mutex>> try_begin_read(const std::shared_ptr<SubscriberCore>& subscriber,
                                                  ErrorOperation operation) {
    if (closed(subscriber)) {
        return std::unexpected(Error{ErrorCode::Closed, operation});
    }

#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::before_subscriber_lock) {
        testing::before_subscriber_lock();
    }
#endif
    std::unique_lock lock(subscriber->operation, std::try_to_lock);
    // A dedicated close must check borrowed before it can mark the handle
    // closed. Resolve that decision before reporting an error to the pump.
    // No callback or central ACK holds operation. Ordinary polling reads
    // retain their non-blocking contention result.
    if (!lock.owns_lock() && subscriber->loaned) {
#ifdef VINC_MESSAGE_BUS_TESTING
        if (testing::loan_admission_contended) {
            testing::loan_admission_contended();
        }
#endif
        lock.lock();
    }

    // Retirement publishes closed before locking. It may still hold the lock
    // or have removed the topology already. Neither case may enter refresh().
    if (subscriber->closed.load()) {
        return std::unexpected(Error{ErrorCode::Closed, operation});
    }

    if (!lock.owns_lock() || subscriber->borrowed) {
        return std::unexpected(Error{ErrorCode::OperationInProgress, operation});
    }

    auto updated = refresh(*subscriber);
    if (!updated) {
        return std::unexpected(updated.error());
    }

    return lock;
}
} // namespace

// An empty success means the slot changed during admission. Retry selection
// without advancing the cursor. The lease owns protection from protect onward.
Result<std::unique_ptr<ReadLease>> acquire_read_lease(const std::shared_ptr<SubscriberCore>& subscriber,
    SubscriberCore::Source& source, const Metadata& candidate, const message::detail::Schema& schema) {
    const auto& descriptor = source.attachment.descriptor;
    auto lease = std::make_unique<ReadLease>();
    lease->topic = subscriber->topic;
    lease->publisher = descriptor.publisher;
    lease->instance = descriptor.id;
    lease->timestamp = candidate.timestamp;
    lease->monotonic_timestamp = candidate.monotonic_timestamp;
    lease->count = candidate.count;
    lease->reader = source.attachment.reader;
    if (!source.ring_buffer->protect(candidate, lease->reader)) {
        return std::unique_ptr<ReadLease>{};
    }

    lease->ring = source.ring_buffer;
    auto access = message::detail::FrameworkAccess::read_record(schema, lease->ring->payload(candidate));
    if (!access) {
        return std::unexpected(storage_error(access.error(), ErrorOperation::Next));
    }

    lease->access = std::move(*access);
    lease->subscriber = subscriber;
    subscriber->borrowed = true;
    source.cursor.store(candidate.sequence, std::memory_order_relaxed);
    return lease;
}

// Owned delivery protects only the bounded copy. Decoding and validation
// may allocate, and must not extend the publisher's collision wait.
template<class Value, class Decode>
Result<Value> read_owned(const SubscriberCore& subscriber, SubscriberCore::Source& source,
                         const Metadata& candidate, Decode& decode) {
    // Allocation and zero-initialization are outside the read protection.
    std::vector<std::byte> bytes(static_cast<std::size_t>(candidate.size));
    auto& ring_buffer = *source.ring_buffer;
    const auto reader = source.attachment.reader;
    // The writer may have recycled the slot since selection/allocation. Revalidate
    // after announcing the lease; retry rather than copying a torn or unrelated message.
    if (!ring_buffer.protect(candidate, reader)) {
        return Value{};
    }

#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::during_reader_copy) {
        testing::during_reader_copy();
    }
#endif
    std::memcpy(bytes.data(), ring_buffer.payload(candidate).data(), bytes.size());
    ring_buffer.unprotect(reader); // Only the bounded payload copy held the lease.
    return decode(std::move(bytes), subscriber, source.attachment.descriptor, candidate);
}

// Merge one candidate per Publisher. Owned deliveries release protection before
// decoding. Only a dedicated read may transfer the protection to the dispatcher.
template<class Value, class Decode>
Result<Value> read_impl(const std::shared_ptr<SubscriberCore>& subscriber, bool latest,
                        const ReadBatch* batch, Decode decode) {
    const auto operation = latest ? ErrorOperation::GetLast : ErrorOperation::Next;
    return guarded(operation, [&]() -> Result<Value> {
        auto lock = try_begin_read(subscriber, operation);
        if (!lock) {
            return std::unexpected(lock.error());
        }

        constexpr bool borrow_payload = std::is_same_v<Value, std::unique_ptr<ReadLease>>;
        if (subscriber->loaned != borrow_payload) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, operation});
        }

        if (subscriber->export_only && subscriber->sources.empty() && subscriber->missing.empty() &&
            subscriber->source_state == SubscriberCore::SourceState::Current) {
            // The registry revokes export subscriptions on the last detach.
            // Never let a stale handle cross a schema change or source restart.
            return std::unexpected(Error{ErrorCode::Closed, operation});
        }

        for (;;) {
            if (subscriber->closed.load()) {
                return std::unexpected(vinc::make_error(ErrorCode::Closed, operation));
            }
            SubscriberCore::Source* selected = nullptr;
            Metadata candidate;
            for (auto& [id, source] : subscriber->sources) {
                if (subscriber->remote && shared_load(source.ring_buffer->header().quarantined)) {
                    continue;
                }

                const auto cursor = source.cursor.load(std::memory_order_relaxed);
                std::uint64_t upper = UINT64_MAX;
                if (batch) {
                    const auto boundary = std::find_if(batch->begin(), batch->end(), [id](const auto& item) {
                        return item.publisher == id;
                    });
                    if (boundary == batch->end() || cursor >= boundary->upper) {
                        continue;
                    }
                    upper = boundary->upper;
                }
                bool retry = false;
                auto metadata = source.ring_buffer->candidate(cursor, latest, upper, &retry);
                if (batch && !retry && source.ring_buffer->alive()) {
                    // A loan evicts its previous slot before commit. Missing sequences up to
                    // this captured publication boundary are already irretrievable.
                    const auto skipped_to = metadata ? (std::min)(upper, metadata->sequence - 1) : upper;
                    if (skipped_to > cursor) {
                        subscriber->record_gap(source, skipped_to);
                    }
                }
                if (!metadata || metadata->sequence > upper) {
                    continue;
                }

                if (!selected || preferred(*metadata, source.attachment.descriptor.rank, candidate,
                                           selected->attachment.descriptor.rank, latest)) {
                    selected = &source;
                    candidate = *metadata;
                }
            }

            if (!selected) {
                const auto code = latest ? ErrorCode::NoPublishedData : ErrorCode::NoNewData;
                return std::unexpected(vinc::make_error(code, operation));
            }
            if (subscriber->max_message_bytes && candidate.size > subscriber->max_message_bytes) {
                if (latest) {
                    return std::unexpected(Error{ErrorCode::CapacityExceeded, operation});
                }
                selected->cursor.store(candidate.sequence, std::memory_order_relaxed);
                {
                    std::lock_guard statistics_lock(subscriber->statistics);
                    ++subscriber->losses.oversized_messages;
                }
                auto& shared = selected->ring_buffer->reader(selected->attachment.reader);
                shared_fetch_add(shared.oversized_messages, 1);
                continue;
            }
            if constexpr (borrow_payload) {
                auto lease = acquire_read_lease(subscriber, *selected, candidate, *decode);
                if (lease && !*lease) {
                    continue;
                }

                return lease;
            } else {
                auto value = read_owned<Value>(*subscriber, *selected, candidate, decode);
                if (value && !*value) {
                    continue;
                }

                if (!value) {
                    const auto failure = storage_error(value.error(), operation);
                    if (!subscriber->remote || !(failure.is(ErrorCode::InvalidData) || failure.is(ErrorCode::TypeMismatch))) {
                        return std::unexpected(failure);
                    }

                    // The generic wire validator cannot prove a typed field layout.
                    // Report this source generation to the importer and isolate it
                    // from the pump without dropping a healthy peer or Topic.
                    shared_store(selected->ring_buffer->header().quarantined, 1);
                    if (latest) {
                        return std::unexpected(failure);
                    }
                    continue;
                }

                // Advance only after a complete local message exists. get_last() intentionally
                // leaves all next() cursors unchanged, including when it returns the same message again.
                if (!latest) {
                    selected->cursor.store(candidate.sequence, std::memory_order_relaxed);
                }

                return value;
            }
        }
    });
}

std::vector<Attachment> inspect_sources(const std::shared_ptr<SubscriberCore>& subscriber) {
    std::vector<Attachment> result;
    std::lock_guard lock(subscriber->transport->mutex);
    auto sources = subscriber->transport->topology.find(subscriber->id);
    if (sources != subscriber->transport->topology.end()) {
        for (auto& [id, attachment] : sources->second.sources) {
            result.push_back(attachment);
        }
    }
    return result;
}

bool closed(const std::shared_ptr<SubscriberCore>& subscriber) noexcept {
    return !subscriber || subscriber->closed.load();
}

bool needs_dispatch(const std::shared_ptr<SubscriberCore>& subscriber) {
#ifdef VINC_DISPATCH_TESTING
    testing::before_dispatch(testing::DispatchPoint::Check, subscriber.get());
#endif
    if (closed(subscriber)) {
        return false;
    }

    // A busy snapshot can cost an extra pass, never a blocked coordinator
    // or an OperationInProgress error for the real reader.
    std::unique_lock lock(subscriber->statistics, std::try_to_lock);
    if (!lock || subscriber->transport->closed ||
        subscriber->source_state.load() != SubscriberCore::SourceState::Current) {
        return true;
    }

    for (const auto& [_, source] : subscriber->sources) {
        if (subscriber->remote && shared_load(source.ring_buffer->header().quarantined)) {
            continue;
        }
        if (shared_load(source.ring_buffer->header().head) != source.cursor.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

SubscriberStats stats(const std::shared_ptr<SubscriberCore>& subscriber) {
    if (!subscriber) {
        return {};
    }
    std::lock_guard lock(subscriber->statistics);
#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::during_subscriber_stats) {
        testing::during_subscriber_stats();
    }
#endif
    auto snapshot = subscriber->losses;
    snapshot.sources.reserve(subscriber->sources.size());
    for (const auto& [id, source] : subscriber->sources) {
        auto loss = source.losses;
        loss.publisher = id;
        snapshot.sources.push_back(loss);
    }
    return snapshot;
}

Result<ReadBatch> capture(const std::shared_ptr<SubscriberCore>& subscriber) {
#ifdef VINC_DISPATCH_TESTING
    testing::before_dispatch(testing::DispatchPoint::Capture, subscriber.get());
#endif
    return guarded(ErrorOperation::Next, [&]() -> Result<ReadBatch> {
        auto lock = try_begin_read(subscriber, ErrorOperation::Next);
        if (!lock) {
            return std::unexpected(lock.error());
        }

        ReadBatch batch;
        batch.reserve(subscriber->sources.size());
        for (auto& [id, source] : subscriber->sources) {
            if (subscriber->remote && shared_load(source.ring_buffer->header().quarantined)) {
                continue;
            }
            batch.push_back({id, shared_load(source.ring_buffer->header().head)});
        }
        return batch;
    });
}

Result<std::unique_ptr<ReadLease>> read_loan_batch(const std::shared_ptr<SubscriberCore>& subscriber,
    const ReadBatch& batch, const message::detail::Schema& schema) {
    return read_impl<std::unique_ptr<ReadLease>>(subscriber, false, &batch, &schema);
}

Result<std::unique_ptr<BaseMessage>> copy_read_loan(const ReadLease& lease, message::detail::Type type,
                                                  Factory factory) {
    return guarded(ErrorOperation::Next, [&]() -> Result<std::unique_ptr<BaseMessage>> {
        message::detail::validate_access(lease.access);
        auto binding = message::detail::copy_image_record(lease.access.image, lease.access.id, type);
        if (!binding) {
            return std::unexpected(storage_error(binding.error(), ErrorOperation::Next));
        }

        auto copy = factory(std::move(*binding));
        MessageAccess::metadata(*copy, lease);
        return copy;
    });
}

// Both decoders run after unprotect, while the local operation lock still owns
// cursor advancement. A rejected image must not silently consume that cursor.
Result<std::unique_ptr<BaseMessage>> decode_message(std::vector<std::byte> bytes,
    const SubscriberCore& subscriber, const Descriptor& publisher, const Metadata& metadata,
    const message::detail::Schema& schema, Factory factory) {
    auto binding = message::detail::adopt_record(std::move(bytes), schema);
    if (!binding) {
        return std::unexpected(binding.error());
    }

    auto value = factory(std::move(*binding));
    MessageAccess::metadata(*value, subscriber.topic, publisher, metadata);
    return value;
}

Result<ImageDelivery> decode_image(std::vector<std::byte> bytes,
    const SubscriberCore& subscriber, const Descriptor& publisher, const Metadata& metadata) {
    const auto capacity = bytes.capacity();
    const auto maximum = static_cast<std::uint64_t>(bytes.size());
    auto image = message::detail::FrameworkAccess::adopt_image(std::move(bytes), subscriber.schema, maximum);
    if (!image) {
        return std::unexpected(image.error());
    }

    return std::make_unique<const ReceivedImage>(ReceivedImage{
        std::move(*image), subscriber.topic, publisher.publisher, subscriber.schema,
        publisher.id, metadata.count, metadata.timestamp, metadata.monotonic_timestamp, capacity});
}

Result<std::unique_ptr<BaseMessage>> read_batch(const std::shared_ptr<SubscriberCore>& subscriber,
    const ReadBatch& batch, const message::detail::Schema& schema, Factory factory) {
    return read_impl<std::unique_ptr<BaseMessage>>(subscriber, false, &batch,
        [&](auto bytes, const auto& core, const auto& publisher, const auto& metadata) {
            return decode_message(std::move(bytes), core, publisher, metadata, schema, factory);
        });
}

Result<std::unique_ptr<BaseMessage>> read(const std::shared_ptr<SubscriberCore>& subscriber,
    bool latest, const message::detail::Schema& schema, Factory factory) {
    return read_impl<std::unique_ptr<BaseMessage>>(subscriber, latest, nullptr,
        [&](auto bytes, const auto& core, const auto& publisher, const auto& metadata) {
            return decode_message(std::move(bytes), core, publisher, metadata, schema, factory);
        });
}

Result<ImageDelivery> read_image_batch(const std::shared_ptr<SubscriberCore>& subscriber, const ReadBatch& batch) {
    return read_impl<ImageDelivery>(subscriber, false, &batch, decode_image);
}

Result<ImageDelivery> ImageSubscriber::get_next() {
    auto batch = capture(core_);
    if (!batch) {
        return std::unexpected(batch.error());
    }

    return read_image_batch(core_, *batch);
}

Result<ImageDelivery> ImageSubscriber::get_last() {
    return read_impl<ImageDelivery>(core_, true, nullptr, decode_image);
}

Result<ImageSubscriber> ImageAccess::subscribe(Client& client, std::string topic,
    std::uint64_t schema_hash, SubscriberOptions options) {
    if (!schema_hash) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Subscribe});
    }

    auto core = client.subscribe_raw(std::move(topic), schema_hash, options);
    if (!core) {
        return std::unexpected(core.error());
    }

    return ImageSubscriber(std::move(*core));
}

Result<ImageSubscriber> ImageAccess::subscribe_export(Client& client, std::string topic,
    std::uint64_t schema_hash, SubscriberOptions options) {
    if (!schema_hash || !valid_address(topic) || topic.starts_with('@') || options.start != StartPosition::NewOnly) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Subscribe});
    }

    auto core = client.subscribe_raw(std::move(topic), schema_hash, options, true);
    if (!core) {
        return std::unexpected(core.error());
    }

    return ImageSubscriber(std::move(*core));
}

Result<ImagePublisher> ImageAccess::advertise_import(Client& client, std::string address,
    std::uint64_t schema_hash, std::string publisher_name, std::uint64_t demand, PublisherOptions options) {
    if (!schema_hash || !demand || !address.starts_with('@') || !valid_address(address) ||
        options.allocation != Allocation::Eager) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Advertise});
    }

    auto core = client.advertise_raw(std::move(address), schema_hash, options, std::move(publisher_name), demand);
    if (!core) {
        return std::unexpected(core.error());
    }

    return ImagePublisher(std::move(*core));
}

bool ImagePublisher::quarantined() const noexcept {
    return core_ && shared_load(core_->mappings.ring->header().quarantined);
}

Result<PublishStatus> ImagePublisher::try_push(std::vector<std::byte> bytes, std::uint64_t timestamp) {
    auto result = guarded(ErrorOperation::Push, [&]() -> Result<PublishStatus> {
        if (!core_ || core_->closed.load()) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Push});
        }

        std::unique_lock lock(core_->operation, std::try_to_lock);
        if (!lock) {
            return std::unexpected(Error{ErrorCode::OperationInProgress, ErrorOperation::Push});
        }

        const auto& ring = core_->mappings.ring;
        if (!ring->alive()) {
            return PublishStatus::NoSubscribers;
        }
        if (quarantined()) {
            return std::unexpected(Error{ErrorCode::InvalidData, ErrorOperation::Push});
        }

        // Validate the independent image before touching a writable slot.
        // Structural errors never evict earlier data or advance the counter.
        const auto& descriptor = ring->descriptor;
        auto image = message::detail::FrameworkAccess::adopt_image(std::move(bytes), descriptor.schema,
                                                                  descriptor.bytes);
        if (!image) {
            return std::unexpected(storage_error(image.error(), ErrorOperation::Push));
        }

        auto acquired = ring->reserve(core_->closed, {ReaderWait::Mode::Import});
        if (!acquired) {
            if (acquired.error().is(ErrorCode::Closed) && !ring->alive()) {
                return PublishStatus::NoSubscribers;
            }

            return std::unexpected(acquired.error());
        }
        const auto& reservation = *acquired;
        if (!reservation) {
            return PublishStatus::NotReady;
        }

        const auto data = image->bytes();
        std::memcpy(reservation->bytes.data(), data.data(), data.size());
        auto published = ring->publish_counted(*reservation, data.size(), timestamp,
                                               osal::monotonic_nanoseconds(), *core_->mappings.counter);
        if (!published) {
            ring->abandon(*reservation);
            // The last release can seal the counter between validation and
            // its increment. A revoked mapping has no audience either way.
            if (!ring->alive()) {
                return PublishStatus::NoSubscribers;
            }

            return std::unexpected(published.error());
        }

        return PublishStatus::Published;
    });
    if (result && *result == PublishStatus::Published) {
        core_->audience->notify_publication();
    }
    return result;
}

}

namespace vinc::message_bus {
struct Client::Impl {
    std::shared_ptr<detail::Transport> transport;
};

Client::Client(std::shared_ptr<Impl> implementation) : impl_(std::move(implementation)) {
}

Client::~Client() = default;

Result<detail::DemandPage> detail::ImageAccess::demands(Client& client, std::string after, Deadline deadline) {
    return guarded(ErrorOperation::ListTopics, [&]() -> Result<DemandPage> {
        if (!after.empty() && (!after.starts_with('@') || !valid_address(after))) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ListTopics});
        }

        control::Bytes payload;
        auto encoded = control::put_string(payload, after);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::ListTopics, encoded.error()));
        }

        auto response = client.impl_->transport->request(ListDemands, std::move(payload), deadline);
        if (!response) {
            return std::unexpected(response.error());
        }

        const Error invalid{ErrorCode::Protocol, ErrorOperation::ListTopics};
        control::Reader reader(*response);
        const auto count = reader.u32();
        if (count > topics_per_page) {
            return std::unexpected(invalid);
        }

        DemandPage result;
        result.topics.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            auto address = read_remote_address(reader);
            const auto schema = reader.u64();
            const auto demand = reader.u64();
            if (address <= after || !schema || !demand) {
                return std::unexpected(invalid);
            }

            after = address;
            result.topics.push_back({std::move(address), schema, demand});
        }
        result.next = reader.string();
        if (!reader.done() || (!result.next.empty() && (count != topics_per_page || result.next != after))) {
            return std::unexpected(invalid);
        }

        return result;
    });
}

vinc::Result<std::shared_ptr<detail::PublisherCore>> Client::advertise_raw(std::string topic, std::uint64_t schema,
    PublisherOptions options, std::string imported_publisher, std::uint64_t demand) {
    return detail::guarded(ErrorOperation::Advertise, [&]() -> vinc::Result<std::shared_ptr<detail::PublisherCore>> {
        const bool imported = demand != 0;
        const bool dedicated = topic.starts_with('!');
        if (!detail::valid_topic_separators(topic) || imported != topic.starts_with('@') ||
            (dedicated && !detail::valid_dedicated_address(topic))) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::Advertise));
        }

        if (options.allocation != Allocation::Eager && options.allocation != Allocation::Lazy) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Advertise});
        }

        // Allocate local ownership before the remote mutation so failures can clean up.
        auto core = std::make_shared<detail::PublisherCore>();
        core->transport = impl_->transport;
        // The policy belongs to this writer across all Lazy mapping epochs.
        // Check the conversion before mutating the central registration.
        if (options.reader_wait_timeout) {
            using namespace std::chrono;
            constexpr auto maximum_wait = duration_cast<milliseconds>((nanoseconds::max)());
            const auto wait = *options.reader_wait_timeout;
            if (wait < milliseconds::zero() || wait > maximum_wait) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Advertise});
            }

            const auto budget = duration_cast<nanoseconds>(wait);
            core->reader_wait = {detail::ReaderWait::Mode::Timed, static_cast<std::uint64_t>(budget.count())};
        }

        control::Bytes payload;
        if (imported) {
            auto encoded = detail::put_remote_address(payload, topic, ErrorOperation::Advertise);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }
        } else if (dedicated) {
            auto encoded = detail::put_dedicated_address(payload, topic, ErrorOperation::Advertise);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }
        } else {
            auto encoded = control::put_string(payload, topic);
            if (!encoded) {
                return std::unexpected(
                    vinc::wrap_error(ErrorCode::InvalidArgument, ErrorOperation::Advertise, encoded.error()));
            }
        }
        control::put_u64(payload, schema);
        std::uint32_t present = 0;
        if (options.allocation == Allocation::Lazy) {
            present |= detail::publisher_lazy;
            core->topic = topic;
        }
        if (options.slots) {
            present |= detail::publisher_slots_present;
        }
        if (options.max_message_bytes) {
            present |= detail::publisher_bytes_present;
        }
        control::put_u32(payload, present);
        if (options.slots) {
            control::put_u32(payload, *options.slots);
        }
        if (options.max_message_bytes) {
            control::put_u64(payload, *options.max_message_bytes);
        }
        if (imported) {
            auto encoded = control::put_string(payload, imported_publisher);
            if (!encoded) {
                return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::Advertise, encoded.error()));
            }
            control::put_u64(payload, demand);
        }
        auto operation = imported ? detail::ImportSource : detail::Advertise;
        if (dedicated) {
            operation = detail::AdvertiseDedicated;
        }
        auto result = impl_->transport->request(operation, std::move(payload), Deadline::max(), options.allocation);
        if (!result) {
            return std::unexpected(result.error());
        }

        detail::RegistrationCleanup cleanup{*impl_->transport, core->release_node, detail::ClosePublisher};
        control::Reader reader(*result);
#ifdef VINC_MESSAGE_BUS_TESTING
        detail::testing::checkpoint(detail::testing::FaultPoint::DescriptorDecode);
#endif
        const auto requested_slots = reader.u32();
        auto descriptor = detail::decode_descriptor(reader);
        // The receive dispatcher already installed the initial count.
        (void)reader.u32();
        auto targets = detail::decode_notification_targets(reader);
        const bool valid_request = requested_slots != 0 && requested_slots <= detail::maximum_ring_buffer_slots;
        const bool matching_request = !options.slots || requested_slots == *options.slots;
        const bool matching_slots = descriptor.slots == (std::max)(detail::minimum_ring_buffer_slots, requested_slots);
        const bool matching_bytes = !options.max_message_bytes || descriptor.bytes == *options.max_message_bytes;
        if (!targets || !reader.done() || !descriptor.id || descriptor.schema != schema ||
            !valid_request || !matching_request || !matching_slots || !matching_bytes) {
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Advertise));
        }
        core->id = descriptor.id;
        core->requested = requested_slots;
        cleanup.id = descriptor.id;
        {
            std::lock_guard lock(impl_->transport->mutex);
            core->audience = impl_->transport->audiences.at(descriptor.id);
        }
#ifdef VINC_MESSAGE_BUS_TESTING
        detail::testing::checkpoint(detail::testing::FaultPoint::PublisherAttach);
#endif
        if (core->audience->lazy) {
            cleanup.done = true;
            return core;
        }

        auto attached = detail::attach_publisher_resources(core->mappings, descriptor);
        if (!attached) {
            if (attached.error().is(ErrorCode::Protocol)) {
                // Invalid dimensions or mapped layout make the success reply
                // untrustworthy, just like malformed descriptor bytes.
                cleanup.id = 0;
            }

            return std::unexpected(attached.error());
        }

        cleanup.done = true;
        return core;
    });
}

Result<TopicConnectionsPage> Client::list_topic_connections(ConnectionCursor after, Deadline deadline) {
    return detail::guarded(ErrorOperation::ListTopicConnections, [&]() -> Result<TopicConnectionsPage> {
        if (!detail::valid_cursor(after)) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ListTopicConnections});
        }

        control::Bytes payload;
        control::put_u32(payload, detail::query_header(after.visibility));
        auto encoded = detail::encode_cursor(payload, after);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }

        auto response = impl_->transport->request(detail::ListTopicConnections, std::move(payload), deadline);
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::ListTopicConnections, response.error()));
        }

        return detail::decode_connections(*response, after);
    });
}

Result<std::vector<SubscriberInfo>> Client::subscribers_info(std::string topic, Deadline deadline) {
    return detail::guarded(ErrorOperation::SubscribersInfo, [&]() -> Result<std::vector<SubscriberInfo>> {
        constexpr auto operation = ErrorOperation::SubscribersInfo;
        if (!detail::valid_subscriber_topic(topic)) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, operation});
        }

        // One timeout for the entire lookup, including any earlier release fence.
        deadline = (std::min)(deadline, std::chrono::steady_clock::now() + config::message_bus_request_timeout);
        control::Bytes name;
        auto encoded = control::put_string(name, topic);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, operation, encoded.error()));
        }

        std::vector<SubscriberInfo> result;
        std::uint64_t ceiling = 0;
        std::uint64_t after = 0;
        for (;;) {
            auto request = name;
            control::put_u64(request, after);
            control::put_u64(request, ceiling);
            auto response = impl_->transport->request(detail::ListSubscribers, std::move(request), deadline);
            if (!response) {
                return std::unexpected(wrap_error(ErrorCode::Io, operation, response.error()));
            }

            auto more = detail::append_subscribers(*response, result, after, ceiling);
            if (!more) {
                return std::unexpected(more.error());
            }
            if (!*more) {
                return result;
            }
        }
    });
}

Result<TopicPage> Client::query_topics(TopicQuery query, Deadline deadline) {
    return detail::guarded(ErrorOperation::ListTopics, [&]() -> Result<TopicPage> {
        auto payload = detail::encode_query(query);
        if (!payload) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::ListTopics, payload.error()));
        }
        auto response = impl_->transport->request(detail::QueryTopics, std::move(*payload), deadline);
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::ListTopics, response.error()));
        }
        return detail::decode_query_page(*response, query);
    });
}

Result<TopicSummaryPage> Client::query_topic_diagnostics(TopicQuery query, Deadline deadline) {
    return detail::guarded(ErrorOperation::InspectTopics, [&]() -> Result<TopicSummaryPage> {
        auto payload = detail::encode_query(query);
        if (!payload) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::InspectTopics, payload.error()));
        }

        auto response = impl_->transport->request(detail::QueryTopicDiagnostics, std::move(*payload), deadline);
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::InspectTopics, response.error()));
        }

        return detail::decode_summary_page(*response, query);
    });
}

Result<std::optional<TopicDiagnostics>> Client::inspect_topic(std::string name, Deadline deadline) {
    return detail::guarded(ErrorOperation::InspectTopics, [&]() -> Result<std::optional<TopicDiagnostics>> {
        if (!detail::valid_topic_key(name)) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
        }
        control::Bytes payload;
        control::put_u32(payload, detail::query_version);
        auto encoded = control::put_string(payload, name);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::InspectTopics, encoded.error()));
        }
        auto response = impl_->transport->request(detail::InspectTopic, std::move(payload), deadline);
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::InspectTopics, response.error()));
        }
        auto page = detail::decode_diagnostics(*response, {});
        if (!page) {
            return std::unexpected(page.error());
        }
        if (!page->next.empty() || (!page->topics.empty() && page->topics.front().name != name)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::InspectTopics});
        }
        if (page->topics.empty()) {
            return std::optional<TopicDiagnostics>{};
        }
        return std::optional<TopicDiagnostics>{std::move(page->topics.front())};
    });
}

Result<TopicDiagnosticsPage> Client::inspect_topics(std::string after) {
    return detail::guarded(ErrorOperation::InspectTopics, [&]() -> Result<TopicDiagnosticsPage> {
        if (!detail::within_address_budget(after) || after.find('\0') != std::string::npos) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
        }

        control::Bytes payload;
        auto encoded = control::put_string(payload, after);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::InspectTopics, encoded.error()));
        }

        auto response = impl_->transport->request(detail::InspectTopics, std::move(payload));
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::InspectTopics, response.error()));
        }

        return detail::decode_diagnostics(*response, after);
    });
}

Result<TopicPage> Client::list_topics(std::string after) {
    return detail::guarded(ErrorOperation::ListTopics, [&]() -> Result<TopicPage> {
        if (!detail::within_address_budget(after)) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ListTopics});
        }
        control::Bytes payload;
        auto encoded = control::put_string(payload, after);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, ErrorOperation::ListTopics, encoded.error()));
        }
        auto response = impl_->transport->request(detail::ListTopics, std::move(payload));
        if (!response) {
            return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::ListTopics, response.error()));
        }
        control::Reader reader(*response);
        const auto count = reader.u32();
        if (count > detail::topics_per_page) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopics});
        }
        TopicPage result;
        std::string previous = after;
        for (std::uint32_t index = 0; index < count; ++index) {
            TopicInfo topic{reader.string(), reader.u64(), reader.u32()};
            if (topic.name <= previous || !detail::valid_topic_key(topic.name) ||
                !topic.schema || !topic.publishers || topic.publishers > detail::maximum_attached_publishers) {
                return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopics});
            }
            previous = topic.name;
            result.topics.push_back(std::move(topic));
        }
        result.next = reader.string();
        if (!reader.done() || (!result.next.empty() && (count == 0 || result.next != previous))) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopics});
        }
        return result;
    });
}

vinc::Result<std::shared_ptr<detail::SubscriberCore>> Client::subscribe_raw(std::string topic, std::uint64_t schema,
    SubscriberOptions options, bool export_only, bool loaned) {
    return detail::guarded(ErrorOperation::Subscribe, [&]() -> vinc::Result<std::shared_ptr<detail::SubscriberCore>> {
        if (!detail::valid_topic_separators(topic) || topic.starts_with('!') != loaned ||
            (loaned && (export_only || options.start != StartPosition::NewOnly ||
                        !detail::valid_dedicated_address(topic)))) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::Subscribe));
        }

        auto core = std::make_shared<detail::SubscriberCore>();
        core->transport = impl_->transport;
        core->schema = schema;
        core->topic = topic;
        core->export_only = export_only;
        core->loaned = loaned;
        core->remote = topic.starts_with('@');
        core->max_message_bytes = options.max_message_bytes;
        control::Bytes payload;
        auto operation = export_only ? detail::ExportSource : detail::Subscribe;
        std::string_view expected;
        if (loaned) {
            auto encoded = detail::put_dedicated_address(payload, topic, ErrorOperation::Subscribe);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }

            operation = detail::SubscribeLoaned;
            expected = detail::dedicated_address(topic).peer;
        } else if (core->remote) {
            if (export_only) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Subscribe});
            }

            auto encoded = detail::put_remote_address(payload, topic, ErrorOperation::Subscribe);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }

            operation = detail::SubscribeRemote;
        } else {
            auto encoded = control::put_string(payload, topic);
            if (!encoded) {
                return std::unexpected(
                    vinc::wrap_error(ErrorCode::InvalidArgument, ErrorOperation::Subscribe, encoded.error()));
            }
        }
        control::put_u64(payload, schema);
        control::put_u32(payload, static_cast<std::uint32_t>(options.start));
        auto result = impl_->transport->request(operation, std::move(payload), Deadline::max(), Allocation::Eager, expected);
        if (!result) {
            return std::unexpected(result.error());
        }

        detail::RegistrationCleanup cleanup{*impl_->transport, core->release_node, detail::Unsubscribe};
        control::Reader reader(*result);
        core->id = reader.u64();
        const auto count = reader.u32();
        if (!core->id || count > detail::maximum_attached_publishers) {
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Subscribe));
        }

        // receive() already validated this complete reply before installing its
        // topology. The ID is now trustworthy even if local decoding allocates.
        cleanup.id = core->id;
        for (std::uint32_t i = 0; i < count; ++i) {
#ifdef VINC_MESSAGE_BUS_TESTING
            detail::testing::checkpoint(detail::testing::FaultPoint::AttachmentDecode);
#endif
            (void)detail::decode_attachment(reader);
        }

        if (!reader.done()) {
            cleanup.id = 0;
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Subscribe));
        }

        {
            // The initial Changed state also covers updates received before
            // the observer was installed. The row cannot keep the core alive.
            std::lock_guard lock(core->transport->mutex);
            core->transport->topology.at(core->id).subscriber = core;
        }
        cleanup.done = true;
        return core;
    });
}

Result<void> detail::enable_notifications(const std::shared_ptr<SubscriberCore>& subscriber) {
    if (!subscriber || subscriber->closed.load()) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::EnableNotifications});
    }
    control::Bytes payload;
    control::put_u64(payload, subscriber->id);
    auto response = subscriber->transport->request(EnableNotifications, std::move(payload));
    if (!response) {
        return std::unexpected(response.error());
    }
    if (!response->empty()) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::EnableNotifications});
    }
    return {};
}

vinc::Result<std::shared_ptr<Client>>
detail::RuntimeAccess::create(ControlTransport connection) {
    if (!connection.send || !connection.close) {
        return std::unexpected(vinc::Error{ErrorCode::InvalidArgument, ErrorOperation::AttachRuntime});
    }
    try {
        auto implementation = std::make_shared<Client::Impl>();
        implementation->transport = std::make_shared<Transport>(std::move(connection));
        return std::shared_ptr<Client>(new Client(std::move(implementation)));
    } catch (const std::bad_alloc&) {
        return std::unexpected(vinc::Error{ErrorCode::ResourceExhausted, ErrorOperation::AttachRuntime});
    }
}

vinc::Result<void> detail::RuntimeAccess::receive(Client& client, control::Frame frame) {
    try {
        auto received = client.impl_->transport->receive(std::move(frame));
        if (!received) {
            shutdown(client);
        }
        return received;
    } catch (const std::bad_alloc&) {
        shutdown(client);
        return std::unexpected(vinc::Error{ErrorCode::ResourceExhausted, ErrorOperation::Receive});
    } catch (...) {
        shutdown(client);
        return std::unexpected(vinc::Error{ErrorCode::Io, ErrorOperation::Receive});
    }
}

namespace {
std::vector<std::shared_ptr<const detail::NotificationDestinations>> notification_snapshots(detail::Transport& transport) {
    std::vector<std::shared_ptr<const detail::NotificationDestinations>> snapshots;
    std::lock_guard lock(transport.mutex);
    for (const auto& [_, audience] : transport.audiences) {
        auto current = audience->routes.snapshot();
        if (current) {
            snapshots.push_back(std::move(current));
        }
    }
    return snapshots;
}
}

Result<void> detail::RuntimeAccess::progress_control(Client& client) {
    return client.impl_->transport->progress();
}

bool detail::RuntimeAccess::begin_parallel_scan(Client& client) noexcept {
    auto& transport = *client.impl_->transport;
    if (!transport.connection.generation || transport.closed.load()) {
        return false;
    }

    // Confirmation only publishes the mapping. Even a lost final reply
    // leaves publishers in direct mode until this coordinator is scanning.
    auto* flag = transport.active_flag.load(std::memory_order_acquire);
    if (flag) {
        flag->begin_scan();
    } else if (!transport.want_flag.load()) {
        transport.want_flag.store(true);
        if (transport.active_flag.load()) {
            transport.want_flag.store(false);
        }
    }
#ifdef VINC_DISPATCH_TESTING
    testing::coalescing_active = flag != nullptr;
#endif
    return flag != nullptr;
}

void detail::RuntimeAccess::end_parallel_scans(Client& client) {
    auto& transport = *client.impl_->transport;
    if (auto* flag = transport.active_flag.load(std::memory_order_acquire)) {
        flag->disable();
    }
#ifdef VINC_DISPATCH_TESTING
    testing::coalescing_active = false;
#endif
    if (!transport.want_flag.load()) {
        return;
    }

    // Serialize with setup replies. An already confirmed mapping is pinned
    // for this generation but cannot enable suppression on its own.
    std::lock_guard lock(transport.mutex);
    transport.want_flag.store(false);
    transport.flag_request = 0;
    transport.flag_health.retire();
}

void detail::RuntimeAccess::progress_notifications(Client& client) {
    const auto now = std::chrono::steady_clock::now();
    auto& writers = client.impl_->transport->flag_writers;
    for (auto it = writers.begin(); it != writers.end();) {
        if (auto writer = it->second.lock()) {
            writer->reopen(now);
            ++it;
        } else {
            it = writers.erase(it);
        }
    }
    for (const auto& snapshot : notification_snapshots(*client.impl_->transport)) {
        for (const auto& destination : *snapshot) {
            destination->reopen(now);
        }
    }
}

detail::NotificationDiagnostics detail::RuntimeAccess::notification_diagnostics(Client& client) {
    auto& totals = *client.impl_->transport->notification_totals;
    std::lock_guard lock(totals.mutex);
    return totals.value;
}

void detail::RuntimeAccess::shutdown(Client& client) noexcept {
    auto& transport = *client.impl_->transport;
    std::lock_guard lock(transport.mutex);
    transport.fail_locked();
}

std::vector<detail::Attachment> detail::RuntimeAccess::inspect_attachments(Client& client) {
    auto& transport = *client.impl_->transport;
    std::lock_guard lock(transport.mutex);
    std::vector<Attachment> result;
    for (const auto& [_, row] : transport.topology) {
        for (const auto& [id, source] : row.sources) {
            result.push_back(source);
        }
    }

    return result;
}
}
