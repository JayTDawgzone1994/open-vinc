#include <vinc/message_bus/detail/connections_protocol.hpp>
#include <vinc/message_bus/detail/summary_protocol.hpp>
#include <vinc/message_bus/detail/dispatch.hpp>
#include <vinc/control/channel.hpp>
// Exercise actual Bus code and Socket sessions at allocation failure boundaries.
// Fault checkpoints throw only in this test executable; data-path tests use real mappings.
#include "bus_test_hooks.hpp"
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/message_bus/detail/topology_protocol.hpp>
#include <vinc_messages/Frame.hpp>
#include <vinc/time.hpp>
#include <vinc/osal/process.hpp>
#include <vinc/detail/runtime_services.hpp>
#include <vinc/common_error.hpp>
#include <vinc/message/detail/framework_access.hpp>
#include <vinc/message/detail/image_format.hpp>
#include <algorithm>
#include <atomic>
#include <future>
#include <limits>
#include <set>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace {
using namespace vinc;
using namespace std::chrono_literals;
namespace bus = vinc::message_bus;
namespace detail = vinc::message_bus::detail;
using detail::testing::FaultPoint;
constexpr auto operation_timeout = 5s;
constexpr auto heartbeat_interval = 100ms;
constexpr auto heartbeat_timeout = 15s;
constexpr std::uint64_t message_bytes = 1024;
constexpr std::uint32_t fixture_slots = 2;
constexpr std::uint32_t fixture_readers = 2;
constexpr std::size_t sessions_per_connection = 2;
// Overrides only this test thread; production has no clock override.
thread_local std::optional<Result<std::uint64_t>> clock_override;
std::atomic<FaultPoint> armed{FaultPoint::None};
std::atomic<bool> fault_hit{false};
std::atomic<bus::ErrorOperation> failed_mapping{};
std::atomic<bool> reject_page{false};
std::atomic<std::size_t> remaining_pending{SIZE_MAX};
std::atomic<std::uint64_t> failed_notification_owner{0};
std::atomic<std::uint64_t> notification_calls{0};

void check(bool condition, const char* reason) {
    if (!condition) {
        throw std::runtime_error(reason);
    }
}

template <class T> T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    return std::move(*result);
}

void ok(Result<void> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}

void ok(Result<bus::PublishStatus> result) {
    check(take(std::move(result)) == bus::PublishStatus::Published, "expected publication");
}

detail::Reservation take_reservation(Result<std::optional<detail::Reservation>> result) {
    auto slot = take(std::move(result));
    check(slot.has_value(), "expected writable slot");
    return *slot;
}

Deadline deadline() {
    return control::Clock::now() + operation_timeout;
}

void arm(FaultPoint point) {
    fault_hit.store(false);
    remaining_pending.store(SIZE_MAX);
    armed.store(point);
}

struct Connection {
    std::unique_ptr<control::Service> service;
    std::shared_ptr<control::Session> central;
    std::shared_ptr<control::Session> module;
    std::shared_ptr<bus::Client> client;
    std::uint64_t next_request = 1;
    bool network_service = false;

    explicit Connection(bool reject_first_release = false, std::uint64_t generation = 0) {
        service = take(control::Service::create(sessions_per_connection));
        auto listener = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream));
        ok(listener.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}));
        ok(listener.listen(1));
        const auto address = take(listener.local_address());
        auto outgoing = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream));
        ok(outgoing.connect_until(address, deadline()));
        auto incoming = take(listener.accept_until(deadline()));
        control::Options options;
        options.role = control::Role::Central;
        options.generation = 1;
        options.token = "bus-cleanup-test";
        options.heartbeat_interval = heartbeat_interval;
        options.heartbeat_timeout = heartbeat_timeout;
        central = take(service->attach(std::move(incoming), options));
        options.role = control::Role::Module;
        module = take(service->attach(std::move(outgoing), options));
        ok(central->wait_open(deadline()));
        ok(module->wait_open(deadline()));
        if (reject_first_release) {
            detail::ControlTransport transport;
            transport.send = [session = module, rejected = false](control::Frame frame) mutable -> Result<void> {
                if (!rejected && frame.operation == detail::ReleaseBatch) {
                    rejected = true;
                    return std::unexpected(Error{control::ErrorCode::Backpressure, control::ErrorOperation::Send});
                }

                return session->send(std::move(frame));
            };
            transport.close = [session = module] { session->close(); };
            client = take(detail::RuntimeAccess::create(std::move(transport)));
        } else {
            client = take(detail::RuntimeAccess::create(module, generation));
        }
    }

    ~Connection() {
        detail::RuntimeAccess::shutdown(*client);
    }

    void reply(const control::Frame& request, control::Bytes body, bool malformed = false) {
        control::Frame response{control::Kind::Response, request.domain, request.operation, request.request};
        control::put_u32(response.payload, detail::result_success);
        response.payload.insert(response.payload.end(), body.begin(), body.end());
        ok(central->send(std::move(response)));
        auto received = detail::RuntimeAccess::receive(*client, take(module->receive_until(deadline())));
        if (malformed) {
            check(!received && received.error().is(bus::ErrorCode::Protocol), "dispatcher rejects malformed routes");
        } else {
            ok(std::move(received));
        }
    }

    void expect_closed() {
        auto sent = module->send({control::Kind::Event, detail::message_bus_domain, detail::Unsubscribe});
        check(!sent && sent.error().is(control::ErrorCode::Closed), "failed transaction must close session");
        const auto retried = client->subscribe<Frame>("must-not-retry");
        check(!retried && retried.error().is(bus::ErrorCode::Closed), "unknown mutation must reject replay");
    }

    void expect_release(std::uint16_t operation, std::uint64_t id) {
        ok(detail::RuntimeAccess::progress_control(*client));
        auto frame = take(central->receive_until(deadline()));
        check(frame.kind == control::Kind::Request && frame.operation == detail::ReleaseBatch && frame.request,
              "release requires a correlated acknowledgement");
        control::Reader reader(frame.payload);
        check(reader.u32() == 1 && reader.u32() == operation && reader.u64() == id && reader.done(),
              "rollback must release exactly its registration");
        reply(frame, {});
    }
};

// Inspect the worker's real page while standing in for the dispatcher.
std::vector<control::Frame> receive_changes(detail::BusManager& manager, Connection& connection, std::uint64_t owner) {
    auto frame = take(connection.module->receive_until(deadline()));
    check(frame.operation == detail::SyncPage, "expected a topology transfer");
    auto page = take(detail::decode_topology_page(frame.payload));
    check(page.final && page.mode == detail::TopologyMode::Delta, "single delta page");
    std::vector<control::Frame> changes;
    ok(detail::visit_topology_records(page.records, [&](auto kind, auto body) -> Result<void> {
        auto& change = changes.emplace_back();
        change.operation = static_cast<std::uint16_t>(kind);
        change.payload.assign(body.begin(), body.end());
        return {};
    }));
    auto ack = take(detail::encode_topology_ack({page.id, detail::TopologyReceipt::Applied}));
    ok(manager.submit(owner, "fixture", connection.central,
        {control::Kind::Event, detail::message_bus_domain, detail::SyncAck, 0, std::move(ack)}));
    return changes;
}

control::Frame receive_single_change(detail::BusManager& manager, Connection& connection, std::uint64_t owner) {
    auto changes = receive_changes(manager, connection, owner);
    check(changes.size() == 1, "one mutation in this transfer");
    return std::move(changes.front());
}

detail::Descriptor descriptor() {
    detail::Descriptor result;
    result.id = 41;
    result.owner = 1;
    result.rank = 1;
    result.schema = Frame::schema().hash;
    result.slots = fixture_slots;
    result.readers = fixture_readers;
    result.bytes = message_bytes;
    result.control = detail::shared_name('c');
    result.data = detail::shared_name('d');
    result.counter = detail::shared_name('t');
    result.publisher = "cleanup-fixture";
    return result;
}

control::Bytes advertisement(const detail::Descriptor& value) {
    control::Bytes body;
    control::put_u32(body, fixture_slots);
    ok(detail::encode_descriptor(body, value));
    control::put_u32(body, 0); // No registered subscribers.
    control::put_u32(body, 0); // No callback destinations in this synthetic reply.
    return body;
}

control::Bytes subscription(std::uint64_t id, const detail::Descriptor* source = nullptr) {
    control::Bytes body;
    control::put_u64(body, id);
    control::put_u32(body, source ? 1 : 0);
    if (source) {
        ok(detail::encode_attachment(body, {*source, 0, 0}));
    }

    return body;
}

void test_notification_install_catchup() {
    Connection connection;
    const auto source = descriptor();
    auto ring = take(detail::RingBuffer::create(source));
    auto counter = take(detail::NamedCounter::create(source.counter));
    const auto name = detail::shared_name('n');
    auto receiver = take(osal::NotificationReceiver::create(name));
    struct Cleanup {
        const std::string& name;
        ~Cleanup() {
            (void)osal::NotificationReceiver::unlink_name(name);
        }
    } cleanup{name};
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->advertise<Frame>("snapshot-catchup");
    });
    connection.reply(take(connection.central->receive_until(deadline())), advertisement(source));
    auto publisher = take(pending.get());
    auto local = make_message<Frame>();
    local->data().sequence = 42;
    ok(publisher.push(*local));
    check(detail::shared_load(ring->header().head) == 1, "publication precedes route installation");

    std::uint64_t revision = 0;
    auto install = [&](bool enabled) {
        control::Frame frame{control::Kind::Event, detail::message_bus_domain, detail::NotificationRoutesChanged};
        control::put_u64(frame.payload, source.id);
        control::put_u32(frame.payload, enabled ? 1 : 0);
        if (enabled) {
            control::put_u64(frame.payload, 2);
            ok(control::put_string(frame.payload, name));
        }
        control::Bytes record;
        detail::append_topology_record(record, frame.operation, frame.payload);
        ++revision;
        frame.operation = detail::SyncPage;
        frame.payload = take(detail::encode_topology_page({{1, revision, 0}, revision - 1, revision,
            detail::TopologyMode::Delta, true, record}));
        ok(detail::RuntimeAccess::receive(*connection.client, std::move(frame)));
        check(take(connection.central->receive_until(deadline())).operation == detail::SyncAck, "receipt");
    };
    install(true);
    ok(receiver.wait_until(deadline()));
    // Reusing a healthy sender must still catch up without a later publication.
    install(true);
    ok(receiver.wait_until(deadline()));
    install(false);
    ok(publisher.push(*local));
    auto empty = receiver.wait_until(std::chrono::steady_clock::now());
    check(!empty && empty.error().is(osal::ErrorCode::Timeout), "removed route must receive no new notification");
    // Fixture teardown owns the remaining registration.
}

void check_nonblocking_publisher(bus::Publisher<Frame>& publisher, detail::RingBuffer& ring, const Frame& sample) {
    const auto original = ring.candidate(0, false);
    check(original && ring.protect(*original, 0), "expected a retained sample to protect");
    const auto before = publisher.stats();
    const auto notifications = notification_calls.load();
    check(take(publisher.push(sample)) == bus::PublishStatus::ReaderTimeout, "zero-wait push must skip");
    auto empty = take(publisher.get_next());
    auto moved = std::move(empty);
    check(!empty.skip_reason() && !moved.available() && moved.skip_reason() == bus::PublishStatus::ReaderTimeout,
          "unavailable loan must carry the skip reason across a move");
    auto invalid = publisher.commit(moved);
    check(!invalid && invalid.error().is(bus::ErrorCode::InvalidLoan), "a timeout must not grant a write loan");
    const auto after = publisher.stats();
    check(after.reader_timeouts == 2 && after.collisions == 2 && after.total_wait_ns == 0 &&
              after.published == before.published && notification_calls.load() == notifications,
          "skipping cannot wait, publish or send a notification");
    ring.unprotect(0);

    moved = take(publisher.get_next());
    check(moved.available() && !moved.skip_reason(), "a skipped loan occupied the next reservation");
    auto blocked = publisher.push(sample);
    check(!blocked && blocked.error().is(bus::ErrorCode::OutstandingLoan), "timeout hid an outstanding loan");
    ok(publisher.commit(moved));
    check(!moved.available() && !moved.skip_reason() && publisher.stats().published == before.published + 1 &&
              notification_calls.load() > notifications,
          "a successful retry must publish and wake readers");
}

void test_publication_notification_failure() {
    Connection connection;
    const auto source = descriptor();
    auto ring = take(detail::RingBuffer::create(source));
    auto counter = take(detail::NamedCounter::create(source.counter));
    const auto first_name = detail::shared_name('n');
    const auto second_name = detail::shared_name('n');
    auto first = take(osal::NotificationReceiver::create(first_name));
    auto second = take(osal::NotificationReceiver::create(second_name));
    struct Cleanup {
        std::string first;
        std::string second;
        ~Cleanup() {
            (void)osal::NotificationReceiver::unlink_name(first);
            (void)osal::NotificationReceiver::unlink_name(second);
        }
    } cleanup{first_name, second_name};
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->advertise<Frame>("notification-test", {.reader_wait_timeout = 0ms});
    });
    control::Bytes body;
    control::put_u32(body, fixture_slots);
    ok(detail::encode_descriptor(body, source));
    control::put_u32(body, 2); // Subscription endpoints.
    control::put_u32(body, 2); // Distinct wakeup destinations.
    control::put_u64(body, 2);
    ok(control::put_string(body, first_name));
    control::put_u64(body, 3);
    ok(control::put_string(body, second_name));
    connection.reply(take(connection.central->receive_until(deadline())), std::move(body));
    auto publisher = take(pending.get());
    ok(first.wait_until(deadline()));
    ok(second.wait_until(deadline()));
    auto local = make_message<Frame>();
    local->data().sequence = 42;
    failed_notification_owner.store(2);
    notification_calls.store(0);
    ok(publisher.push(*local));
    ok(second.wait_until(deadline()));
    check(detail::shared_load(ring->header().head) == 1, "signal follows committed head");
    auto status = detail::RuntimeAccess::notification_diagnostics(*connection.client);
    check(status.degraded && status.target == 2 && status.failures == 1,
        "first notify failure preserves publication and target diagnostics");
    auto loan = take(publisher.get_next());
    loan->data().sequence = 43;
    ok(publisher.commit(loan));
    ok(second.wait_until(deadline()));
    check(detail::shared_load(ring->header().head) == 2, "loan publication remains successful");
    check(notification_calls.load() == 4, "first failure permits the next normal publication retry");
    ok(publisher.push(*local));
    ok(second.wait_until(deadline()));
    check(notification_calls.load() == 5, "repeated sender failure is rate limited, other routes progress");
    failed_notification_owner.store(0);
    std::this_thread::sleep_for(config::notification_retry_interval);
    detail::RuntimeAccess::progress_notifications(*connection.client);
    ok(first.wait_until(deadline()));
    status = detail::RuntimeAccess::notification_diagnostics(*connection.client);
    check(!status.degraded && status.recoveries == 1 && status.last_error.has_value(),
        "low-frequency reopen catches up and retains failure history");
    ok(publisher.push(*local));
    ok(first.wait_until(deadline()));
    check_nonblocking_publisher(publisher, *ring, *local);
    control::Frame invalid{control::Kind::Event, detail::message_bus_domain, detail::NotificationRoutesChanged};
    control::put_u64(invalid.payload, 0);
    control::put_u32(invalid.payload, 0);
    auto rejected = detail::RuntimeAccess::receive(*connection.client, std::move(invalid));
    check(!rejected && rejected.error().is(bus::ErrorCode::Protocol), "zero Publisher route identity is malformed");
}

void test_image_validation() {
    namespace format = message::detail::format;
    Connection connection;
    auto source = descriptor();
    // The fixture writes wire bytes directly, so malformed input reaches the real reader.
    auto ring = take(detail::RingBuffer::create(source));
    auto pending = std::async(std::launch::async, [&] {
        return detail::ImageAccess::subscribe(*connection.client, "image-validation", source.schema);
    });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(42, &source));
    auto images = take(pending.get());
    auto typed_pending = std::async(std::launch::async, [&] {
        return connection.client->subscribe<Frame>("image-validation");
    });
    control::Bytes typed_body;
    control::put_u64(typed_body, 43);
    control::put_u32(typed_body, 1);
    ok(detail::encode_attachment(typed_body, {source, 1, 0}));
    connection.reply(take(connection.central->receive_until(deadline())), std::move(typed_body));
    auto typed = take(typed_pending.get());
    auto message = make_message<Frame>();
    message->data().sequence = 17;
    const auto original = take(message->snapshot());
    auto bytes = std::vector<std::byte>(original.bytes().begin(), original.bytes().end());
    auto read = [&](std::size_t offset) {
        std::uint64_t value = 0;
        for (unsigned index = 0; index < format::integer_bytes; ++index) {
            value |= std::uint64_t(std::to_integer<unsigned>(bytes.at(offset + index))) << (index * 8);
        }
        return value;
    };
    auto write = [&](std::size_t offset, std::uint64_t value, unsigned width = format::integer_bytes) {
        for (unsigned index = 0; index < width; ++index) {
            bytes.at(offset + index) = std::byte((value >> (index * 8)) & 255);
        }
    };
    const auto table = read(format::header::descriptor_table);
    const auto root = read(format::header::size);
    const auto root_descriptor = table + root * format::descriptor::size;
    const auto first_field = read(read(root_descriptor));
    const auto field_descriptor = table + first_field * format::descriptor::size;
    std::atomic<bool> closed{false};
    std::uint64_t count = 0;
    auto publish_bytes = [&] {
        auto reserved = take_reservation(ring->reserve(closed));
        check(bytes.size() <= reserved.bytes.size(), "image fixture capacity");
        std::copy(bytes.begin(), bytes.end(), reserved.bytes.begin());
        ++count;
        ok(ring->publish(reserved, bytes.size(), count, count, count));
    };
    publish_bytes();
    auto valid = take(images.get_last());
    auto typed_value = take(typed.get_last());
    check(valid->publisher_id == source.id && valid->publisher_name == source.publisher &&
          valid->timestamp == typed_value->get_message_timestamp() &&
          valid->monotonic_timestamp == typed_value->get_message_monotonic_timestamp() &&
          valid->topic_count == typed_value->get_topic_count(), "typed/image metadata mismatch");

    // uint64 -> double has the same layout width, but disagrees with Frame's field schema.
    constexpr std::uint32_t double_scalar_code = 10;
    write(field_descriptor + format::descriptor::scalar, double_scalar_code, format::tag_bytes);
    publish_bytes();
    auto structural = take(images.get_last());
    auto rejected = typed.get_last();
    check(!rejected && rejected.error().is(bus::ErrorCode::TypeMismatch), "typed field validation relaxed");
    auto canonical = take(message::detail::FrameworkAccess::canonical_image(structural->image, message_bytes));
    check(!Frame::from_bytes(canonical.bytes()), "generic validation claimed typed compatibility");
    check(detail::shared_load(ring->reader(0).token) == 0 && detail::shared_load(ring->reader(1).token) == 0,
          "validation retained a shared Reader lease");

    write(root_descriptor + format::descriptor::schema_hash, source.schema ^ 1);
    publish_bytes();
    auto batch = take(detail::capture(detail::ImageAccess::core(images)));
    // Consume the retained structural record, then repeatedly reject the bad one.
    take(detail::read_image_batch(detail::ImageAccess::core(images), batch));
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        auto failed = detail::read_image_batch(detail::ImageAccess::core(images), batch);
        check(!failed && failed.error().is(bus::ErrorCode::TypeMismatch), "failed image advanced cursor");
        const auto stats = images.stats();
        check(stats.lost_messages == 1 && stats.overwrite_events == 1 && stats.sources.size() == 1 &&
              stats.sources.front().lost_messages == 1 && stats.sources.front().overwrite_events == 1,
              "retrying a rejected image changed the confirmed gap");
    }
    auto bad = images.get_last();
    check(!bad && bad.error().is(bus::ErrorCode::TypeMismatch) && !bad.error().causes().empty(),
          "image schema mismatch lost storage cause");
    write(root_descriptor + format::descriptor::schema_hash, source.schema);
    write(format::header::descriptor_table, UINT64_MAX);
    publish_bytes();
    bad = images.get_last();
    check(!bad && bad.error().is(bus::ErrorCode::InvalidData), "malformed image accepted");
    check(detail::shared_load(ring->reader(0).token) == 0, "failed image validation retained lease");
    check(take(Frame::from_bytes(valid->image.bytes()))->data().sequence.get() == 17,
          "later corruption changed retained image");

    // An unknown hash needs no C++ class or decoder registry.
    bytes.assign(original.bytes().begin(), original.bytes().end());
    constexpr std::uint64_t unknown_hash = 0x123456789abcdefULL;
    write(root_descriptor + format::descriptor::schema_hash, unknown_hash);
    source = descriptor();
    source.schema = unknown_hash;
    auto unknown_ring = take(detail::RingBuffer::create(source));
    auto unknown_pending = std::async(std::launch::async, [&] {
        return detail::ImageAccess::subscribe(*connection.client, "unknown-image", unknown_hash);
    });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(44, &source));
    auto unknown = take(unknown_pending.get());
    auto reserved = take_reservation(unknown_ring->reserve(closed));
    std::copy(bytes.begin(), bytes.end(), reserved.bytes.begin());
    ok(unknown_ring->publish(reserved, bytes.size(), 1, 1, 1));
    check(take(unknown.get_last())->schema_hash == unknown_hash, "unknown schema was not delivered");
}

void test_publication_times() {
    Connection connection;
    const auto source = descriptor();
    auto ring = take(detail::RingBuffer::create(source));
    auto counter = take(detail::NamedCounter::create(source.counter));
    auto advertise = std::async(std::launch::async, [&] {
        return connection.client->advertise<Frame>("time-test");
    });
    connection.reply(take(connection.central->receive_until(deadline())), advertisement(source));
    auto publisher = take(advertise.get());
    auto subscribe = std::async(std::launch::async, [&] {
        return connection.client->subscribe<Frame>("time-test");
    });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(42, &source));
    auto subscriber = take(subscribe.get());

    auto local = make_message<Frame>();
    local->data().sequence = 42;
    clock_override = 1000;
    ok(publisher.push(*local));
    auto first = take(subscriber.get_last());
    check(first->get_message_timestamp() == 1000 && first->get_message_monotonic_timestamp() > 0,
          "push delivers both framework clocks");
    check(local->get_message_timestamp() == 0 && local->get_message_monotonic_timestamp() == 0,
          "push never mutates source metadata");
    auto copy = std::make_unique<Frame>(*first);
    check(copy->get_message_timestamp() == first->get_message_timestamp() &&
              copy->get_message_monotonic_timestamp() == first->get_message_monotonic_timestamp(),
          "message copy preserves both publication clocks");
    auto serialized = std::vector<std::uint8_t>{};
    ok(first->serialize(serialized));
    ok(copy->deserialize(serialized));
    check(copy->get_message_timestamp() == first->get_message_timestamp() &&
              copy->get_message_monotonic_timestamp() == first->get_message_monotonic_timestamp(),
          "payload decoding preserves both destination timestamps");

    clock_override = 500;
    ok(publisher.push(*first));
    auto replayed = take(subscriber.get_last());
    check(replayed->get_message_timestamp() == 500 &&
              replayed->get_message_monotonic_timestamp() >= first->get_message_monotonic_timestamp(),
          "republishing replaces source times even when UTC moves backward");
    check(first->get_message_timestamp() == 1000, "republishing preserves the local received message");
    auto loan = take(publisher.get_next());
    clock_override = 0;
    ok(publisher.commit(loan));
    auto committed = take(subscriber.get_last());
    check(committed->get_message_timestamp() == 0 && committed->get_message_monotonic_timestamp() > 0,
          "commit samples at publication, and Unix epoch zero is valid");

    const auto published = detail::shared_load(ring->header().head);
    clock_override = std::unexpected(Error{common::ErrorCode::TimestampOutOfRange, common::ErrorOperation::ReadTime});
    auto failed = publisher.push(*local);
    check(!failed && failed.error().is(bus::ErrorCode::TimestampUnavailable) &&
              failed.error().is_operation(bus::ErrorOperation::Push) &&
              failed.error().causes().size() == 1 &&
              failed.error().causes().front().domain == ErrorDomain::Common,
          "clock failure returns Bus classification and preserves Common cause");
    check(detail::shared_load(ring->header().head) == published, "failed push cannot publish partial metadata");
    clock_override = (std::numeric_limits<std::uint64_t>::max)();
    ok(publisher.push(*local));
    auto maximum = take(subscriber.get_last());
    check(maximum->get_message_timestamp() == (std::numeric_limits<std::uint64_t>::max)(),
          "retry after failed push preserves all timestamp bits");
    auto failed_loan = take(publisher.get_next());
    const auto before_failure = detail::shared_load(ring->header().head);
    clock_override = std::unexpected(Error{common::ErrorCode::TimestampOutOfRange, common::ErrorOperation::ReadTime});
    auto failed_commit = publisher.commit(failed_loan);
    check(!failed_commit && failed_commit.error().is(bus::ErrorCode::TimestampUnavailable) &&
              failed_commit.error().is_operation(bus::ErrorOperation::Commit), "commit reports clock failure");
    check(detail::shared_load(ring->header().head) == before_failure, "failed commit leaves publication head unchanged");
    auto outstanding = publisher.get_next();
    check(!outstanding && outstanding.error().is(bus::ErrorCode::OutstandingLoan),
          "post-seal failure retains existing outstanding-loan policy");
    clock_override.reset();
}

void test_send_failure() {
    Connection connection;
    arm(FaultPoint::RequestSend);
    auto result = connection.client->subscribe<Frame>("send-failure");
    check(!result && result.error().is(bus::ErrorCode::ResourceExhausted), "send exception becomes Result");
    check(fault_hit.load() && remaining_pending.load() == 0, "send exception must return pending capacity");
    connection.expect_closed();
}

void test_advertise_failure(FaultPoint point) {
    Connection connection;
    const auto source = descriptor();
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->advertise<Frame>("advertise-failure");
    });
    const auto request = take(connection.central->receive_until(deadline()));
    arm(point);
    connection.reply(request, advertisement(source));
    check(pending.wait_until(deadline()) == std::future_status::ready, "advertise must finish");
    auto result = pending.get();
    check(!result && result.error().is(bus::ErrorCode::ResourceExhausted), "advertise exception becomes Result");
    check(fault_hit.load() && remaining_pending.load() == 0, "advertise failure must return pending capacity");
    if (point == FaultPoint::PublisherAttach) {
        connection.expect_release(detail::ClosePublisher, source.id);
        check(connection.module->state() == control::State::Open, "known rollback need not close session");
    } else {
        connection.expect_closed();
    }
}

void test_subscribe_failure(FaultPoint point) {
    Connection connection;
    const auto source = descriptor();
    constexpr std::uint64_t subscription_id = 42;
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->subscribe<Frame>("subscribe-failure");
    });
    const auto request = take(connection.central->receive_until(deadline()));
    arm(point);
    connection.reply(request, subscription(subscription_id, &source));
    check(pending.wait_until(deadline()) == std::future_status::ready, "subscribe must finish");
    auto result = pending.get();
    check(!result && result.error().is(bus::ErrorCode::ResourceExhausted), "subscribe exception becomes Result");
    check(fault_hit.load() && remaining_pending.load() == 0, "subscribe failure must return pending capacity");
    if (point == FaultPoint::ResponseCopy) {
        connection.expect_closed();
        return;
    }

    connection.expect_release(detail::Unsubscribe, subscription_id);
    check(detail::RuntimeAccess::inspect_attachments(*connection.client).empty(), "rollback removes topology");
    // A known rollback leaves this session usable and releases its local request slot.
    auto next = std::async(std::launch::async, [&] {
        return connection.client->subscribe<Frame>("after-rollback");
    });
    const auto next_request = take(connection.central->receive_until(deadline()));
    connection.reply(next_request, subscription(subscription_id + 1));
    auto subscriber = take(next.get());
    auto closing = std::async(std::launch::async, [&] { return subscriber.close(); });
    connection.expect_release(detail::Unsubscribe, subscription_id + 1);
    ok(closing.get());
}

enum class MalformedReply {
    Truncated,
    Schema,
    ZeroId,
    Dimensions
};

void test_malformed_advertise(MalformedReply kind) {
    Connection connection;
    auto source = descriptor();
    if (kind == MalformedReply::Schema) {
        ++source.schema;
    } else if (kind == MalformedReply::ZeroId) {
        source.id = 0;
    } else if (kind == MalformedReply::Dimensions) {
        source.slots = 0;
    }

    auto body = advertisement(source);
    if (kind == MalformedReply::Truncated) {
        body.pop_back();
    }

    auto pending = std::async(std::launch::async, [&] {
        return connection.client->advertise<Frame>("malformed-success");
    });
    const auto request = take(connection.central->receive_until(deadline()));
    connection.reply(request, std::move(body),
        kind == MalformedReply::Truncated || kind == MalformedReply::ZeroId || kind == MalformedReply::Dimensions);
    auto result = pending.get();
    check(!result && result.error().is(bus::ErrorCode::Protocol), "malformed success must report Protocol");
    connection.expect_closed();
}

// Drive the real manager via real control frames, without a module dispatcher.
// These tests own every simulated owner and guarantee no payload access during exited().
// A Publisher may receive a count delta ahead of the next command reply.
// Use the real dispatcher and send its receipt before continuing the fixture.
void dispatch_page(detail::BusManager& manager, Connection& connection, std::uint64_t owner,
                   control::Frame page) {
    check(page.operation == detail::SyncPage, "expected a topology page");
    ok(detail::RuntimeAccess::receive(*connection.client, std::move(page)));
    auto ack = take(connection.central->receive_until(deadline()));
    check(ack.operation == detail::SyncAck, "expected a topology receipt");
    ok(manager.submit(owner, "fixture", connection.central, std::move(ack), {}, connection.network_service));
}

control::Frame receive_response(detail::BusManager& manager, Connection& connection, std::uint64_t owner) {
    for (;;) {
        auto frame = take(connection.module->receive_until(deadline()));
        if (frame.kind == control::Kind::Response) {
            return frame;
        }

        dispatch_page(manager, connection, owner, std::move(frame));
    }
}

Result<control::Bytes> manager_request(detail::BusManager& manager, Connection& connection, std::uint64_t owner,
                               std::uint16_t operation, control::Bytes payload, std::string notification = {}) {
    control::Frame frame{control::Kind::Request, detail::message_bus_domain, operation,
                         connection.next_request++, std::move(payload)};
    ok(connection.module->send(std::move(frame)));
    auto request = take(connection.central->receive_until(deadline()));
    ok(manager.submit(owner, "cleanup-owner", connection.central, std::move(request), std::move(notification)));
    auto response = receive_response(manager, connection, owner);
    auto decoded = take(detail::decode_response(response.payload));
    if (decoded.failure) {
        return std::unexpected(*decoded.failure);
    }

    return control::Bytes(decoded.body.begin(), decoded.body.end());
}

enum class CounterFault { None, Reserve, Retire, RetireAllocation, Size, SizeAndUnlink, Map };
#ifdef __linux__
thread_local CounterFault native_counter_fault = CounterFault::None;
// Native calls made on the fixture thread only. Names identify the exact
// failed allocation even when the other half of the ring also needs cleanup.
thread_local unsigned ring_maps_before_failure = 0;
thread_local unsigned ring_sizes_before_failure = 0;
thread_local std::string_view ring_unlink_denied;
#endif

// One fixture represents one journal reservation. The Bus worker is its only
// writer. Tests inspect it after drain_until synchronizes with that worker.
struct CounterJournal final : vinc::detail::ResourceNames {
    explicit CounterJournal(CounterFault fault) : fault(fault) {}
    CounterFault fault;
    std::string name = detail::shared_name('t');
    bool reserved = false;
    unsigned retire_calls = 0;
    const Error journal_error{osal::ErrorCode::PermissionDenied};

    Result<std::string> reserve() override {
        if (fault == CounterFault::Reserve) {
            return std::unexpected(journal_error);
        }

        reserved = true;
#ifdef __linux__
        native_counter_fault = fault;
#endif
        return name;
    }

    Result<void> retire(std::string_view requested) override {
        check(reserved && requested == name, "retired unowned reservation");
        ++retire_calls;
        if (fault == CounterFault::RetireAllocation) {
            throw std::bad_alloc();
        }

        if (fault == CounterFault::Retire) {
            return std::unexpected(journal_error);
        }

        reserved = false;
        return {};
    }
};

void test_counter_registration(CounterFault fault, bool collide = false) {
    auto journal = std::make_shared<CounterJournal>(fault);
    // An independent owner preserves its mapping and initial value across collision.
    std::shared_ptr<detail::NamedCounter> original;
    if (collide) {
        original = take(detail::NamedCounter::create(journal->name));
        check(take(original->next()) == 1, "initialize original counter");
    }

    Connection connection;
    auto manager = take(detail::BusManager::create({}, journal));
    control::Bytes payload;
    ok(control::put_string(payload, "registration/test"));
    control::put_u64(payload, Frame::schema().hash);
    control::put_u32(payload, 0);
    constexpr std::uint64_t owner = 1;
    auto result = manager_request(*manager, connection, owner, detail::Subscribe, std::move(payload));
    ok(manager->drain_until(deadline()));
    auto diagnostic = manager->last_registration_cleanup_failure();

    if (fault == CounterFault::Reserve) {
        check(!result && result.error().is_operation(bus::ErrorOperation::CreateTopic), "reserve failure");
        check(!journal->reserved && journal->retire_calls == 0 && !diagnostic, "retired failed reserve");
        return;
    }

    if (fault == CounterFault::None && !collide) {
        check(result && journal->reserved && journal->retire_calls == 0, "successful counter handoff");
        manager->exited(owner);
        ok(manager->drain_until(deadline()));
        check(!journal->reserved && journal->retire_calls == 1 && !diagnostic, "counter owner retirement");
        return;
    }

    check(!result && result.error().is(bus::ErrorCode::Io), "unexpected counter failure");
    const auto operation = fault == CounterFault::Map ? bus::ErrorOperation::MapCounter
                                                       : bus::ErrorOperation::CreateCounter;
    check(result.error().is_operation(operation), "lost primary operation");
    const auto causes = result.error().causes();
    check(!causes.empty() && causes.back().domain == ErrorDomain::Osal, "lost OSAL primary failure");
    if (collide) {
        check(causes.back().code == static_cast<int>(osal::ErrorCode::AlreadyExists), "lost collision cause");
        auto reopened = take(detail::NamedCounter::open(journal->name));
        check(take(reopened->next()) == 2, "colliding object changed or lost");
    }

#ifdef __linux__
    if (fault == CounterFault::Map) {
        check(causes.back().native.value() == ENOMEM, "lost native mapping failure");
    }
    if (fault == CounterFault::Size || fault == CounterFault::SizeAndUnlink) {
        check(causes.back().native.value() == ENOSPC, "lost native initialization failure");
    }
#endif
    if (fault == CounterFault::Retire || fault == CounterFault::RetireAllocation || fault == CounterFault::SizeAndUnlink) {
        check(journal->reserved && diagnostic && diagnostic->counter && diagnostic->counter->resource_name == journal->name &&
              diagnostic->primary == result.error(), "lost recovery evidence or primary cause");
        if (fault == CounterFault::Retire) {
            check(journal->retire_calls == 1 && diagnostic->counter->cleanup == journal->journal_error,
                  "journal removal failure lost or retried");
        } else if (fault == CounterFault::RetireAllocation) {
            check(journal->retire_calls == 1 && diagnostic->counter->cleanup.is(bus::ErrorCode::ResourceExhausted),
                  "allocation during retirement hid the primary failure");
        } else {
#ifdef __linux__
            check(journal->retire_calls == 0 && diagnostic->counter->cleanup.is_operation(osal::ErrorOperation::UnlinkSharedMemory) &&
                  diagnostic->counter->cleanup.native.value() == EACCES && causes.back().native.value() == ENOSPC,
                  "uncertain unlink retired reservation or replaced primary errno");
            auto retained = take(osal::SharedMemory::open(journal->name, osal::SharedMemoryAccess::ReadOnly));
            ok(osal::SharedMemory::unlink_name(journal->name));
#endif
        }
        return;
    }

    check(!diagnostic && !journal->reserved && journal->retire_calls == 1, "confirmed rollback must retire once");
    if (!collide) {
        auto missing = osal::SharedMemory::open(journal->name, osal::SharedMemoryAccess::ReadOnly);
        check(!missing && missing.error().is(osal::ErrorCode::NotFound), "rollback left an owned mapping");
    }
}

control::Bytes advertise_payload(const std::string& topic, bus::Allocation allocation = bus::Allocation::Eager) {
    control::Bytes payload;
    ok(control::put_string(payload, topic));
    control::put_u64(payload, Frame::schema().hash);
    auto flags = detail::publisher_slots_present | detail::publisher_bytes_present;
    if (allocation == bus::Allocation::Lazy) {
        flags |= detail::publisher_lazy;
    }
    control::put_u32(payload, flags);
    control::put_u32(payload, fixture_slots);
    control::put_u64(payload, message_bytes);
    return payload;
}

detail::Descriptor register_publisher(detail::BusManager& manager, Connection& connection,
                                      std::uint64_t owner, const std::string& topic, std::uint32_t expected_routes = 0) {
    auto body = take(manager_request(manager, connection, owner, detail::Advertise, advertise_payload(topic)));
    control::Reader reader(body);
    check(reader.u32() == fixture_slots, "Advertise resolved request count");
    auto value = detail::decode_descriptor(reader);
    const auto subscribers = reader.u32();
    check(subscribers >= expected_routes && subscribers <= value.readers, "initial subscriber count");
    const auto routes = reader.u32();
    check(routes == expected_routes, "Advertise route count");
    for (std::uint32_t index = 0; index < routes; ++index) {
        check(reader.u64() != 0 && !reader.string().empty(), "authenticated destination identity");
    }
    check(reader.done(), "manager descriptor and routes must be complete");
    return value;
}

detail::Attachment register_subscriber(detail::BusManager& manager, Connection& connection,
                                       std::uint64_t owner, const std::string& topic) {
    control::Bytes payload;
    ok(control::put_string(payload, topic));
    control::put_u64(payload, Frame::schema().hash);
    control::put_u32(payload, 0);
    auto body = take(manager_request(manager, connection, owner, detail::Subscribe, std::move(payload)));
    control::Reader reader(body);
    check(reader.u64() != 0 && reader.u32() == 1, "fixture needs one publisher");
    auto value = detail::decode_attachment(reader);
    check(reader.done(), "manager attachment must be complete");
    return value;
}

template <class Action>
auto client_request(detail::BusManager& manager, Connection& connection, std::uint64_t owner,
                    Action action, FaultPoint point = FaultPoint::None, std::string notification = {}) {
    auto pending = std::async(std::launch::async, std::move(action));
    auto request = take(connection.central->receive_until(deadline()));
    ok(manager.submit(owner, "rollback-owner", connection.central, std::move(request), std::move(notification),
                      connection.network_service));
    auto response = receive_response(manager, connection, owner);
    arm(point);
    ok(detail::RuntimeAccess::receive(*connection.client, std::move(response)));
    check(pending.wait_until(deadline()) == std::future_status::ready, "client request must finish");
    return pending.get();
}

// These fixtures drive the real protocol and own the trusted service bit.
// No VINC network sockets or discovery timing are needed to exercise admission.
struct NetworkFixture {
    static constexpr std::uint64_t app_mid = 1;
    static constexpr std::uint64_t service_mid = 2;
    Connection app;
    Connection service;
    std::unique_ptr<detail::BusManager> manager = take(detail::BusManager::create());

    NetworkFixture() {
        ok(manager->configure_network("home"));
        service.network_service = true;
    }

    template<class F> auto local(F action) {
        return client_request(*manager, app, app_mid, std::move(action));
    }

    template<class F> auto network(F action) {
        return client_request(*manager, service, service_mid, std::move(action));
    }

    void receive_attach() {
        dispatch_page(*manager, app, app_mid, take(app.module->receive_until(deadline())));
        ok(manager->drain_until(deadline()));
    }

    detail::DemandPage demands(std::string after = {}) {
        return take(network([&] { return detail::ImageAccess::demands(*service.client, after, deadline()); }));
    }

    auto import_source(std::string name, std::uint64_t demand, std::string publisher) {
        return network([&] {
            return detail::ImageAccess::advertise_import(*service.client, name, Frame::schema().hash,
                publisher, demand, {fixture_slots, message_bytes});
        });
    }
};

void test_network_admission() {
    {
        Connection regular;
        auto disabled = take(detail::BusManager::create());
        auto refused = client_request(*disabled, regular, 1, [&] {
            return regular.client->subscribe<Frame>("@other/topic");
        });
        check(!refused && refused.error().is(bus::ErrorCode::NetworkDisabled), "disabled service accepted a demand");
        check(!disabled->configure_network("late"), "changed identity after first submission");
    }

    NetworkFixture fixture;
    auto& app = *fixture.app.client;
    auto& service = *fixture.service.client;
    for (const auto* name : {"@", "@/x", "@other", "@other/", "@bad.name/a", "@BAD/a", "@other/@peer/a"}) {
        auto invalid = app.subscribe<Frame>(name);
        check(!invalid && invalid.error().is(bus::ErrorCode::InvalidArgument), "invalid network address accepted");
    }

    const auto self = fixture.local([&] { return app.subscribe<Frame>("@home/image"); });
    check(!self && self.error().is(bus::ErrorCode::InvalidArgument), "self subscription accepted");
    const auto invalid = service.advertise<Frame>("@other/image");
    check(!invalid && invalid.error().is(bus::ErrorCode::InvalidArgument), "ordinary remote Publisher accepted");
    auto unauthorized = fixture.local([&] { return detail::ImageAccess::demands(app, {}, deadline()); });
    check(!unauthorized && unauthorized.error().is(bus::ErrorCode::NetworkAccessDenied), "ordinary demand query");
    auto publish = fixture.local([&] {
        return detail::ImageAccess::advertise_import(app, "@other/image", Frame::schema().hash, "camera", 1);
    });
    check(!publish && publish.error().is(bus::ErrorCode::NetworkAccessDenied), "ordinary Module imported");
    auto read = fixture.local([&] {
        return detail::ImageAccess::subscribe_export(app, "image", Frame::schema().hash);
    });
    check(!read && read.error().is(bus::ErrorCode::NetworkAccessDenied), "ordinary Module exported");
    check(fixture.demands().topics.empty(), "rejected requests left a demand");

    auto missing = fixture.network([&] {
        return detail::ImageAccess::subscribe_export(service, "image", Frame::schema().hash + 1);
    });
    check(!missing && missing.error().is(bus::ErrorCode::NoPublishedData), "export without a publisher");
    auto publisher = take(fixture.local([&] {
        return app.advertise<Frame>("image", {fixture_slots, message_bytes, bus::Allocation::Lazy});
    }));
    auto mismatch = fixture.network([&] {
        return detail::ImageAccess::subscribe_export(service, "image", Frame::schema().hash + 1);
    });
    check(!mismatch && mismatch.error().is(bus::ErrorCode::TypeMismatch), "unmatched export schema");

    auto retained = detail::ImageAccess::subscribe_export(
        service, "image", Frame::schema().hash, {.start = bus::StartPosition::OldestRetained});
    check(!retained && retained.error().is(bus::ErrorCode::InvalidArgument), "export allowed historical replay");

    auto reader = take(fixture.network([&] {
        return detail::ImageAccess::subscribe_export(service, "image", Frame::schema().hash);
    }));
    fixture.receive_attach();
    auto sample = make_message<Frame>();
    sample->data().sequence = 45;
    ok(publisher.push(*sample));
    auto image = take(reader.get_next());
    check(take(Frame::from_bytes(image->image.bytes()))->data().sequence.get() == 45, "lazy export image");
    ok(fixture.local([&] { return publisher.close(); }));
    dispatch_page(*fixture.manager, fixture.service, fixture.service_mid,
                  take(fixture.service.module->receive_until(deadline())));
    auto retired = reader.get_next();
    check(!retired && retired.error().is(bus::ErrorCode::Closed), "export kept reading after last source");

    // The old export handle remains alive, but must not pin the old schema.
    auto replacement = take(fixture.local([&] {
        return detail::ImageAccess::subscribe(app, "image", Frame::schema().hash + 1);
    }));
    ok(fixture.network([&] { return reader.close(); }));
    ok(fixture.local([&] { return replacement.close(); }));
}

void test_network_demand() {
    NetworkFixture fixture;
    auto& app = *fixture.app.client;
    auto& service = *fixture.service.client;
    const std::string name = "@" + std::string(vinc::detail::maximum_instance_name_bytes, 'a') +
        "/" + std::string(detail::maximum_name_bytes, 't');
    auto subscribe = [&] { return take(fixture.local([&] { return app.subscribe<Frame>(name); })); };
    check(!app.subscribe<Frame>(name + "x"), "network address expanded the local Topic budget");
    auto sub = subscribe();
    const auto initial = fixture.demands();
    check(initial.topics.size() == 1 && initial.topics.front().name == name &&
          initial.topics.front().schema == Frame::schema().hash, "maximum remote Topic truncated");
    const auto id = initial.topics.front().id;
    auto sub2 = subscribe();
    auto shared = fixture.demands();
    check(shared.topics.size() == 1 && shared.topics.front().id == id, "demand was not shared");
    ok(fixture.local([&] { return sub2.close(); }));
    check(fixture.demands().topics.front().id == id, "removed a still-needed demand");

    auto source = take(fixture.import_source(name, id, "camera"));
    fixture.receive_attach();
    check(!detail::ImageAccess::subscribe_export(service, name, Frame::schema().hash), "allowed relay");
    auto info = take(fixture.local([&] { return app.inspect_topic(name, deadline()); }));
    check(info && info->name == name && info->publishers.front().name == "camera", "truncated diagnostics");

    auto sample = make_message<Frame>();
    sample->data().sequence = 32;
    auto original = take(sample->snapshot());
    std::vector<std::byte> image(original.bytes().begin(), original.bytes().end());
    auto malformed = image;
    malformed.pop_back();
    check(!source.try_push(std::move(malformed), 1), "malformed image reached the ring");
    ok(source.try_push(image, 1234567));
    auto retained = take(sub.get_last());
    check(retained->publisher_name() == "camera" && retained->topic_name() == name &&
          retained->get_message_timestamp() == 1234567 && retained->get_message_monotonic_timestamp() != 0 &&
          retained->publisher_instance() == info->publishers.front().id && retained->get_topic_count() == 1,
          "import metadata mismatch");

    // Hold the reader token across wraparound. No sleeps, no indefinite
    // reserve, no eviction of the protected sample when the import is dropped.
    const auto& core = detail::DispatchAccess::core(sub);
    auto attachment = detail::inspect_sources(core).front();
    auto view = take(detail::RingBuffer::open(attachment.descriptor, false));
    auto first = view->candidate(0, false);
    check(first && view->protect(*first, attachment.reader), "reader protection");
    for (std::uint32_t i = 1; i < attachment.descriptor.slots; ++i) {
        ok(source.try_push(image, 1234567 + i));
    }
    check(take(source.try_push(image, 777)) == bus::PublishStatus::NotReady, "busy reader not reported");
    const auto statistics = view->stats(attachment.descriptor.slots);
    check(statistics.collisions == 1 && statistics.reader_timeouts == 0, "import charged a local timeout");
    view->unprotect(attachment.reader);
    check(take(detail::read_image_batch(core, take(detail::capture(core))))->timestamp == 1234567,
          "busy import evicted an existing sample");
    ok(source.try_push(image, 888));

    ok(fixture.local([&] { return sub.close(); }));
    // The service may be behind on dispatch while a registry snapshot already
    // reflects this retirement. Its stale handle must not fault the Session.
    control::Bytes cut;
    control::put_u64(cut, info->publishers.front().id);
    control::Bytes records;
    detail::append_topology_record(records, detail::snapshot_cut, cut);
    control::Frame snapshot{control::Kind::Event, detail::message_bus_domain, detail::SyncPage};
    snapshot.payload = take(detail::encode_topology_page({{fixture.service_mid, 1, 0}, 0, 1,
        detail::TopologyMode::Snapshot, true, records}));
    ok(detail::RuntimeAccess::receive(service, std::move(snapshot)));
    auto ack = take(fixture.service.central->receive_until(deadline()));
    check(take(detail::decode_topology_ack(ack.payload)).receipt == detail::TopologyReceipt::Applied,
          "snapshot with revoked import not applied");
    auto new_sub = subscribe();
    auto active = fixture.demands();
    check(active.topics.size() == 1 && active.topics.front().id != id, "reused remote generation");
    check(take(source.try_push(image, 999)) == bus::PublishStatus::NoSubscribers,
          "stale generation still writable");
    auto stale = fixture.import_source(name, id, "camera");
    check(!stale && stale.error().is(bus::ErrorCode::Closed), "late advertisement crossed generations");
    auto empty = new_sub.get_last();
    check(!empty && empty.error().is(bus::ErrorCode::NoPublishedData), "stale import reached fresh subscriber");
    ok(fixture.network([&] { return source.close(); }));
    ok(fixture.local([&] { return new_sub.close(); }));
    check(fixture.demands().topics.empty(), "closed demand was not retired");
    check(retained->data().sequence.get() == 32, "retirement broke independently owned delivery");
}

void test_network_quarantine() {
    NetworkFixture fixture;
    auto& app = *fixture.app.client;
    const std::string topic = "@other/frames";
    auto sub = take(fixture.local([&] { return app.subscribe<Frame>(topic); }));
    const auto demand = fixture.demands().topics.front().id;
    auto bad = take(fixture.import_source(topic, demand, "bad-camera"));
    fixture.receive_attach();
    auto good = take(fixture.import_source(topic, demand, "good-camera"));
    fixture.receive_attach();

    namespace format = message::detail::format;
    auto image = take(make_message<Frame>()->snapshot());
    std::vector<std::byte> bytes(image.bytes().begin(), image.bytes().end());
    const auto read = [&](std::size_t offset) {
        std::uint64_t value = 0;
        for (unsigned index = 0; index < format::integer_bytes; ++index) {
            value |= std::uint64_t(std::to_integer<unsigned>(bytes.at(offset + index))) << (index * 8);
        }
        return value;
    };

    // A same-width scalar tag passes generic validation but fails typed adoption.
    const auto table = read(format::header::descriptor_table);
    const auto root_descriptor = table + read(format::header::size) * format::descriptor::size;
    const auto field = table + read(read(root_descriptor)) * format::descriptor::size;
    auto invalid = bytes;
    constexpr auto double_scalar = std::byte{10};
    invalid.at(field + format::descriptor::scalar) = double_scalar;
    ok(bad.try_push(std::move(invalid), 10));
    ok(good.try_push(bytes, 11));
    const auto& core = detail::DispatchAccess::core(sub);
    const auto factory = [](message::detail::Binding binding) -> std::unique_ptr<BaseMessage> {
        return std::unique_ptr<Frame>(new Frame(message::detail::RecordAccess::bind<Frame>(std::move(binding))));
    };
    auto accepted = take(detail::read_batch(core, take(detail::capture(core)), Frame::schema(), factory));
    check(accepted->publisher_name() == "good-camera" && bad.quarantined() && !good.quarantined(),
          "typed rejection affected other imports");
    check(!detail::needs_dispatch(core), "bad source left perpetual callback work");
    check(!bad.try_push(bytes, 12) && take(sub.get_last())->get_message_timestamp() == 11,
          "quarantined source delivered again");
    ok(fixture.local([&] { return sub.close(); }));
    ok(fixture.network([&] { return bad.close(); }));
    ok(fixture.network([&] { return good.close(); }));
}

void process_release(detail::BusManager&, Connection&, std::uint64_t, std::uint16_t);

// Pause only the Host dispatcher. The Bus keeps accepting subscriptions and
// exceeding its delta history, while the caller never runs a user pump.
void test_subscriber_demand(bus::Allocation allocation = bus::Allocation::Eager) {
    std::atomic<unsigned> sends{0};
    Connection writer;
    Connection reader;
    detail::ControlTransport transport;
    transport.send = [&](control::Frame frame) {
        sends.fetch_add(1);
        return writer.module->send(std::move(frame));
    };
    transport.close = [&] { writer.module->close(); };
    writer.client = take(detail::RuntimeAccess::create(std::move(transport)));

    auto manager = take(detail::BusManager::create());
    const std::string topic = "demand/frames";
    auto publisher = take(client_request(*manager, writer, 1, [&] {
        return writer.client->advertise<Frame>(topic, {fixture_slots, message_bytes, allocation});
    }));
    check(!publisher.has_subscribers() && publisher.subscriber_count() == 0, "initially idle");
    constexpr auto readers = config::message_bus_topology_history_records + 2;
    for (std::size_t index = 0; index < readers; ++index) {
        (void)register_subscriber(*manager, reader, 2, topic);
    }
    check(!publisher.has_subscribers(), "pending pages must not leak uncommitted demand");

    auto first = take(writer.module->receive_until(deadline()));
    auto stale = first;
    dispatch_page(*manager, writer, 1, std::move(first));
    check(publisher.subscriber_count() == 1, "first observed endpoint");
    auto snapshot = take(writer.module->receive_until(deadline()));
    auto page = take(detail::decode_topology_page(snapshot.payload));
    check(page.mode == detail::TopologyMode::Snapshot && page.final, "overflow needs a complete snapshot");
    dispatch_page(*manager, writer, 1, std::move(snapshot));
    ok(detail::RuntimeAccess::receive(*writer.client, std::move(stale)));
    const auto before = sends.load();
    check(publisher.has_subscribers() && publisher.subscriber_count() == readers,
          "old page cannot undo the recovered count");
    check(sends.load() == before, "local demand must not send a control request");
    ok(publisher.push(*make_message<Frame>()));

    manager->exited(2);
    ok(manager->drain_until(deadline()));
    const auto until = deadline();
    while (publisher.has_subscribers()) {
        dispatch_page(*manager, writer, 1, take(writer.module->receive_until(until)));
    }
    ok(client_request(*manager, writer, 1, [&] { return publisher.close(); }));
    check(!publisher.has_subscribers() && publisher.subscriber_count() == 0, "closed Publisher is empty");
    manager->exited(1);
    ok(manager->drain_until(deadline()));
}

void test_subscriber_pages() {
    Connection reader;
    Connection monitor;
    auto manager = take(detail::BusManager::create());
    const std::string topic = "demand/exact";
    constexpr std::uint64_t observer = 3;
    const auto subscribe = [&](const std::string& name) {
        control::Bytes payload;
        ok(control::put_string(payload, name));
        control::put_u64(payload, Frame::schema().hash);
        control::put_u32(payload, 0);
        auto body = take(manager_request(*manager, reader, 2, detail::Subscribe, std::move(payload)));
        control::Reader reply(body);
        const auto id = reply.u64();
        check(id && reply.u32() == 0 && reply.done(), "subscriber-only registration");
        return id;
    };

    auto invalid = monitor.client->subscribers_info("bad.topic");
    check(!invalid && invalid.error().is(bus::ErrorCode::InvalidArgument), "reject invalid topic locally");
    auto missing = take(client_request(*manager, monitor, observer, [&] {
        return monitor.client->subscribers_info(topic);
    }));
    check(missing.empty(), "absent topic must return an empty result");

    constexpr auto count = 2 * detail::subscribers_per_page + 1;
    std::vector<std::uint64_t> expected;
    for (std::size_t index = 0; index < count; ++index) {
        (void)subscribe(topic + "/other");
        expected.push_back(subscribe(topic));
    }

    const auto until = deadline();
    auto pending = std::async(std::launch::async, [&] { return monitor.client->subscribers_info(topic, until); });
    for (unsigned page = 0; page < 3; ++page) {
        auto query = take(monitor.central->receive_until(until));
        check(query.operation == detail::ListSubscribers, "expected exact subscriber query");
        control::Reader cursor(query.payload);
        const auto after = page ? expected[page * detail::subscribers_per_page - 1] : 0;
        check(cursor.string() == topic && cursor.u64() == after &&
              cursor.u64() == (page ? expected.back() : 0) && cursor.done(), "page cursor or ceiling drifted");
        ok(manager->submit(observer, "rollback-owner", monitor.central, std::move(query)));
        auto response = take(monitor.module->receive_until(until));
        if (page == 0) {
            (void)subscribe(topic);
        }
        ok(detail::RuntimeAccess::receive(*monitor.client, std::move(response)));
    }
    auto rows = take(pending.get());
    check(rows.size() == count, "new registrations or other Topics escaped the query boundary");
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        check(row.mid == 2 && row.module_name == "cleanup-owner" && row.subscription_id == expected[index],
              "wrong central identity or registration order");
    }
    manager->exited(2);
    manager->exited(observer);
    ok(manager->drain_until(deadline()));
}

// Hold the second page past the original deadline. Neither a partial result
// nor a late read-only response may be mistaken for a fresh query.
void test_subscriber_timeout() {
    Connection monitor;
    constexpr auto budget = 300ms;
    const auto until = control::Clock::now() + budget;
    auto pending = std::async(std::launch::async, [&] {
        return monitor.client->subscribers_info("demand/timeout", until);
    });
    auto first = take(monitor.central->receive_until(deadline()));
    control::Bytes body;
    constexpr auto count = detail::subscribers_per_page;
    control::put_u64(body, count + 1);
    control::put_u32(body, count);
    control::put_u32(body, 1);
    for (std::uint64_t id = 1; id <= count; ++id) {
        control::put_u64(body, id);
        control::put_u64(body, 1);
        ok(control::put_string(body, "reader"));
    }
    monitor.reply(first, std::move(body));
    auto second = take(monitor.central->receive_until(deadline()));
    auto result = pending.get();
    check(!result && result.error().is_operation(bus::ErrorOperation::SubscribersInfo) &&
          !result.error().causes().empty() &&
          result.error().causes().front().code == static_cast<std::int32_t>(bus::ErrorCode::Timeout),
          "timeout must discard earlier pages");
    auto retry = std::async(std::launch::async, [&] { return monitor.client->subscribers_info("other", deadline()); });
    auto fresh = take(monitor.central->receive_until(deadline()));
    check(fresh.request > second.request, "timed-out lookup poisoned the Session");
    control::Bytes empty;
    control::put_u64(empty, 0);
    control::put_u32(empty, 0);
    control::put_u32(empty, 0);
    control::Bytes late;
    control::put_u64(late, count + 1);
    control::put_u32(late, 1);
    control::put_u32(late, 0);
    control::put_u64(late, count + 1);
    control::put_u64(late, 1);
    ok(control::put_string(late, "last-reader"));
    monitor.reply(second, std::move(late));
    monitor.reply(fresh, std::move(empty));
    check(take(retry.get()).empty(), "retry consumed the stale reply");
}

void test_summary_timeout() {
    Connection connection;
    constexpr auto wait_budget = 150ms;
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->query_topic_diagnostics({}, control::Clock::now() + wait_budget);
    });
    auto request = take(connection.central->receive_until(deadline()));
    check(request.operation == detail::QueryTopicDiagnostics, "one summary request per page");
    auto result = pending.get();
    check(!result && result.error().is(bus::ErrorCode::Io) &&
          result.error().is_operation(bus::ErrorOperation::InspectTopics), "timed-out summary classification");
    auto causes = result.error().causes();
    check(!causes.empty() && causes.front().domain == ErrorDomain::MessageBus &&
          causes.front().code == static_cast<int>(bus::ErrorCode::Timeout), "retain timeout cause");
    connection.reply(request, take(detail::encode_summary_page({})));
    check(connection.module->state() == control::State::Open, "late summary must not close session");

    auto retry = std::async(std::launch::async, [&] {
        return connection.client->query_topic_diagnostics({}, deadline());
    });
    auto next = take(connection.central->receive_until(deadline()));
    check(next.request > request.request, "new request after timeout");
    bus::TopicSummary retry_row;
    retry_row.name = "retry";
    retry_row.schema = Frame::schema().hash;
    connection.reply(next, take(detail::encode_summary_page({{retry_row}, {}})));
    auto page = take(retry.get());
    check(page.topics.size() == 1 && page.topics.front().name == "retry", "late response cannot satisfy retry");
}

void test_summary_work_limit() {
    Connection writers;
    Connection readers;
    Connection monitor;
    constexpr std::uint64_t writer = 71;
    constexpr std::uint64_t reader = 72;
    constexpr std::uint64_t observer = 73;
    constexpr auto publishers = detail::maximum_attached_publishers;
    constexpr auto subscribers = detail::summary_reader_pairs / publishers + 1;
    bus::Limits limits;
    limits.subscribers_per_topic = subscribers;
    auto manager = take(detail::BusManager::create(limits));
    auto invalid = take(detail::encode_query({}));
    invalid.front() = std::byte{255};
    auto rejected = manager_request(*manager, writers, writer, detail::QueryTopicDiagnostics, std::move(invalid));
    check(!rejected && rejected.error().is(bus::ErrorCode::Protocol) &&
          rejected.error().is_operation(bus::ErrorOperation::InspectTopics), "bad summary visibility");

    const auto first = register_publisher(*manager, writers, writer, "cost/a");
    for (std::uint32_t index = 0; index < publishers; ++index) {
        register_publisher(*manager, writers, writer, "cost/b");
    }
    register_publisher(*manager, writers, writer, "cost/c");

    for (std::size_t index = 0; index < subscribers; ++index) {
        control::Bytes body;
        ok(control::put_string(body, "cost/b"));
        control::put_u64(body, Frame::schema().hash);
        control::put_u32(body, 0);
        (void)take(manager_request(*manager, readers, reader, detail::Subscribe, std::move(body)));
    }

    std::set<std::uint64_t> endpoints;
    std::string after;
    std::size_t writers_seen = 0;
    std::size_t readers_seen = 0;
    do {
        auto page = take(manager->describe_topic("cost/b", after, deadline()));
        check(page && page->publishers.size() + page->subscribers.size() <= detail::query_page_entries,
              "central endpoint page size");
        for (const auto& item : page->publishers) {
            check(item.publisher.owner == writer && item.allocation == bus::Allocation::Eager &&
                  endpoints.insert(item.publisher.id).second, "unique publisher endpoint");
            ++writers_seen;
        }
        for (const auto& sub : page->subscribers) {
            check(sub.mid == reader && sub.module_name == "cleanup-owner" &&
                  endpoints.insert(sub.subscription_id).second, "unique subscriber endpoint");
            ++readers_seen;
        }
        after = page->next;
        if (!after.empty()) {
            check(!manager->describe_topic("cost/a", after, deadline()), "cursor bound to exact name");
            check(!manager->query_topics({"cost/b", 0, after}, deadline()), "cursor bound to method");
        }
    } while (!after.empty());
    check(writers_seen == publishers && readers_seen == subscribers, "endpoint scan lost registrations");

    // One eligible Topic spans several endpoint pages. Its entire membership
    // must be returned even when a page boundary separates the two roles.
    bus::ConnectionCursor cursor;
    cursor.visibility = bus::TopicVisibility::InUse;
    do {
        auto page = take(client_request(*manager, monitor, observer, [&] {
            return monitor.client->list_topic_connections(cursor, deadline());
        }));
        check(page.next.visibility == cursor.visibility, "graph lost the requested view");
        for (const auto& endpoint : page.connections) {
            check(endpoint.key.topic == "cost/b" && endpoint.key.visibility == cursor.visibility &&
                  endpoints.erase(endpoint.key.id) == 1, "unexpected or repeated filtered endpoint");
        }
        cursor = std::move(page.next);
    } while (!cursor.topic.empty());
    check(endpoints.empty(), "filtered graph omitted endpoints");

    bus::TopicQuery query;
    const auto read = [&] {
        return take(client_request(*manager, monitor, observer, [&] {
            return monitor.client->query_topic_diagnostics(query, deadline());
        }));
    };
    const auto head = read();
    check(head.topics.size() == 1 && head.topics.front().name == "cost/a" && !head.next.empty(),
          "budget stops before expensive row");

    // Removing the preceding key cannot invalidate or skip the deferred row.
    control::Bytes close;
    control::put_u64(close, first.id);
    (void)take(manager_request(*manager, writers, writer, detail::ClosePublisher, std::move(close)));
    query.cursor = head.next;
    const auto heavy = read();
    check(heavy.topics.size() == 1 && heavy.topics.front().name == "cost/b" && !heavy.next.empty(),
          "one oversized workload makes forward progress");
    check(heavy.topics.front().publishers.size() == publishers && heavy.topics.front().subscribers == subscribers,
          "never split the diagnostic row");
    query.cursor = heavy.next;
    const auto tail = read();
    check(tail.topics.size() == 1 && tail.topics.front().name == "cost/c" && tail.next.empty(),
          "resume after expensive row");
    manager->exited(reader);
    manager->exited(writer);
    manager->exited(observer);
    ok(manager->drain_until(deadline()));
}

// The directory contains query/1000 through query/1256. The high end is
// deliberately beyond a full scan turn, even for an almost empty result.
void check_prefix_queries(detail::BusManager& manager) {
    const auto range = [&](bus::TopicQuery query) {
        return manager.query_topics(std::move(query), deadline(), detail::TopicMatch::Prefix);
    };
    const auto exact = take(range({"query/1256", 0, {}}));
    check(exact.topics.size() == 1 && exact.topics.front().name == "query/1256" && exact.next.empty(),
          "prefix seek includes the lower bound");
    const auto missing = take(range({"query/1020/", 0, {}}));
    check(missing.topics.empty() && missing.next.empty(), "prefix stops before the next unrelated key");
    const auto middle = take(range({"1256", 0, {}}));
    check(middle.topics.empty() && middle.next.empty(), "prefix does not match a substring");
    check(!range({}), "empty prefix does not list everything");

    bus::TopicQuery filter{"query/11", Frame::schema().hash, {}};
    const auto first = take(range(filter));
    check(first.topics.size() == detail::query_page_entries && !first.next.empty(), "prefix first page");
    filter.cursor = first.next;
    check(!manager.query_topics(filter, deadline()), "prefix cursor rejected by substring query");
    auto changed = filter;
    changed.search = "query/12";
    check(!range(changed), "prefix binds search bytes");
    changed = filter;
    changed.schema = 0;
    check(!range(changed), "prefix binds schema");
    changed = {"query/11", Frame::schema().hash, {}};
    changed.cursor = take(manager.query_topics(changed, deadline())).next;
    check(!changed.cursor.empty() && !range(changed), "substring cursor rejected by prefix query");

    filter.cursor.clear();
    std::size_t seen = 0;
    do {
        auto page = take(range(filter));
        check(!page.topics.empty(), "no empty tail outside the prefix");
        for (const auto& entry : page.topics) {
            check(entry.name == "query/" + std::to_string(1100 + seen), "ordered prefix traversal");
            ++seen;
        }
        filter.cursor = std::move(page.next);
    } while (!filter.cursor.empty() && seen <= 100);
    check(seen == 100 && filter.cursor.empty(), "prefix range ends inside the registry");

    const std::uint64_t other_schema = Frame::schema().hash == 1 ? 2 : 1;
    bus::TopicQuery absent_schema{"query/", other_schema, {}};
    const auto skipped = take(range(absent_schema));
    check(skipped.topics.empty() && !skipped.next.empty(), "prefix scan charges schema misses");
    absent_schema.cursor = skipped.next;
    check(take(detail::query_position(absent_schema)).after == "query/1127", "prefix scan is bounded");
}

void test_prefix_changes() {
    auto manager = take(detail::BusManager::create());
    Connection retiring;
    Connection remaining;
    constexpr std::uint64_t old_owner = 1;
    constexpr std::uint64_t new_owner = 2;
    const auto add = [&](Connection& connection, std::uint64_t owner, std::string name) {
        control::Bytes body;
        ok(control::put_string(body, name));
        control::put_u64(body, Frame::schema().hash);
        control::put_u32(body, 0);
        (void)take(manager_request(*manager, connection, owner, detail::Subscribe, std::move(body)));
    };
    const std::string prefix = "vision/鏡頭/";
    const auto key = [&](std::size_t index) {
        return prefix + std::to_string(100 + index);
    };
    constexpr auto batch = detail::query_page_entries;
    for (std::size_t i = 0; i < batch; ++i) {
        add(retiring, old_owner, key(i));
        add(remaining, new_owner, key(batch + i));
    }
    add(remaining, new_owner, "z/unrelated");
    bus::TopicQuery filter{prefix, 0, {}};
    const auto read = [&] {
        return take(manager->query_topics(filter, deadline(), detail::TopicMatch::Prefix));
    };
    const auto first = read();
    check(first.topics.size() == batch && !first.next.empty(), "prefix boundary needs a continuation");
    filter.cursor = first.next;

    // Remove the last consumed key and insert an earlier name. Resume by key,
    // not by a live iterator or a count that changes with the registry.
    manager->exited(old_owner);
    ok(manager->drain_until(deadline()));
    add(remaining, new_owner, prefix + "000");
    const auto second = read();
    check(second.topics.size() == batch && second.next.empty(), "range ends on a full page");
    for (std::size_t i = 0; i < batch; ++i) {
        check(second.topics[i].name == key(batch + i), "prefix cursor survived removal");
    }
    filter.cursor.clear();
    const auto refreshed = read();
    check(!refreshed.topics.empty() && refreshed.topics.front().name == prefix + "000",
          "fresh range sees an earlier insertion");
    manager->exited(new_owner);
    ok(manager->drain_until(deadline()));
}

void test_topic_queries() {
    Connection registration;
    Connection connection;
    constexpr std::uint64_t owner = 73;
    constexpr std::size_t count = 257;
    bus::Limits limits;
    limits.max_topics = 0;
    auto manager = take(detail::BusManager::create(limits));
    for (std::size_t index = 0; index < count; ++index) {
        control::Bytes body;
        ok(control::put_string(body, "query/" + std::to_string(1000 + index)));
        control::put_u64(body, Frame::schema().hash);
        control::put_u32(body, 0);
        (void)take(manager_request(*manager, registration, owner, detail::Subscribe, std::move(body)));
    }
    check_prefix_queries(*manager);
    auto query = [&](const bus::TopicQuery& selection) {
        return client_request(*manager, connection, owner + 1, [&] {
            return connection.client->query_topics(selection, deadline());
        });
    };
    const auto summaries = [&](const bus::TopicQuery& filter) {
        return client_request(*manager, connection, owner + 1, [&] {
            return connection.client->query_topic_diagnostics(filter, deadline());
        });
    };
    bus::TopicQuery selection;
    selection.search = "1256";
    selection.schema = Frame::schema().hash;
    for (std::size_t page = 0; page < count / detail::query_scan_entries; ++page) {
        auto empty = take(summaries(selection));
        check(empty.topics.empty() && !empty.next.empty(), "empty diagnostic scan continues");
        selection.cursor = empty.next;
    }
    const auto hit = take(summaries(selection));
    check(hit.topics.size() == 1 && hit.topics.front().name == "query/1256" &&
          hit.topics.front().subscribers == 1 && hit.topics.front().publishers.empty() &&
          hit.next.empty(), "summary finds distant subscriber-only row");
    selection = {};
    selection.search = "1256";
    auto first = take(query(selection));
    check(first.topics.empty() && !first.next.empty(), "nonmatching scan must advance, not claim completion");
    const auto central = take(manager->query_topics(selection, deadline()));
    check(central.topics.empty() && central.next == first.next, "central and Host scans use the same bound");
    auto expired = manager->query_topics(selection, control::Clock::now());
    check(!expired && expired.error().is(bus::ErrorCode::Timeout), "expired local read rejected");
    check(!manager->describe_topic("!peer/topic", {}, deadline()), "dedicated lookup needs a complete key");
    check(!take(manager->inspect_topic("query/absent", deadline())), "missing is not a query failure");
    const auto readers_only = take(manager->describe_topic("query/1256", {}, deadline()));
    check(readers_only && readers_only->publishers.empty() && readers_only->subscribers.size() == 1,
          "subscriber-only Topic is visible centrally");
    bus::TopicQuery in_use;
    in_use.visibility = bus::TopicVisibility::InUse;
    const auto inactive = take(summaries(in_use));
    check(inactive.topics.empty() && inactive.next.empty(), "no reader-only entry consumes InUse scan budget");
    bus::TopicQuery subscribed;
    subscribed.visibility = bus::TopicVisibility::Subscribed;
    const auto reader_page = take(query(subscribed));
    check(reader_page.topics.size() == detail::query_page_entries && !reader_page.next.empty(),
          "Subscribed includes waiting readers");
    in_use.cursor = reader_page.next;
    check(!manager->query_topics(in_use, deadline()), "cross-view query cursor rejected");
    auto position = take(detail::query_position({selection.search, 0, first.next}));
    check(position.after == "query/1127", "single request obeys scan budget");
    selection.cursor = first.next;
    auto second = take(query(selection));
    check(second.topics.empty() && !second.next.empty(), "second bounded empty search page");
    selection.cursor = second.next;
    auto last = take(query(selection));
    check(last.topics.size() == 1 && last.topics[0].name == "query/1256" &&
        last.topics[0].publishers == 0 && last.next.empty(), "find unlisted subscriber-only Topic");
    selection = {};
    std::set<std::string> names;
    do {
        const auto page = take(query(selection));
        check(page.topics.size() <= detail::query_page_entries, "bounded result count");
        for (const auto& topic : page.topics) {
            check(names.insert(topic.name).second, "unique Topic traversal");
        }
        selection.cursor = page.next;
    } while (!selection.cursor.empty());
    check(names.size() == count, "complete registry traversal");
    std::size_t pages = 0;
    do {
        const auto page = take(summaries(selection));
        check(!page.topics.empty() && page.topics.size() <= detail::query_page_entries, "bounded summaries");
        for (const auto& row : page.topics) {
            check(names.erase(row.name) == 1, "summary matches original registry exactly once");
        }
        selection.cursor = page.next;
        ++pages;
    } while (!selection.cursor.empty() && pages <= count);
    check(selection.cursor.empty() && names.empty(), "summary traversal terminates without gaps");
    check(pages == (count + detail::query_page_entries - 1) / detail::query_page_entries,
          "one round trip per 16 lightweight rows");
    const auto exact = take(client_request(*manager, connection, owner + 1, [&] {
        return connection.client->inspect_topic("query/1256", deadline());
    }));
    check(exact && exact->publishers.empty() && exact->subscribers == 1, "exact subscriber-only diagnostics");
    const auto missing = take(client_request(*manager, connection, owner + 1, [&] {
        return connection.client->inspect_topic("query/missing", deadline());
    }));
    check(!missing, "missing is distinct from query failure");
    bus::TopicQuery stale;
    stale.cursor = take(detail::query_cursor(stale, "other-central", "query/1000"));
    auto rejected_summary = summaries(stale);
    check(!rejected_summary, "reject foreign summary cursor");
    check(take(summaries({})).topics.size() == detail::query_page_entries, "Session survives bad summary query");
    auto rejected = query(stale);
    check(!rejected, "previous central cursor rejected");
    stale.cursor = take(detail::query_cursor(stale, "other-central", "query/1000"));
    stale.search = "changed";
    check(!detail::encode_query(stale), "cursor cannot be reused with another filter");
    check(take(query({})).topics.size() == detail::query_page_entries, "bad query does not close Session");
    manager->exited(owner);
    ok(manager->drain_until(deadline()));
}

// Manual comparison only. Both control timings include the fixture's async
// dispatch and socket round trip. Keep logging outside the measured intervals.
void measure_eager_publisher() {
    constexpr std::uint64_t owner = 1;
    constexpr unsigned warmup_rounds = 4;
    constexpr unsigned measured_rounds = 32;
    constexpr unsigned pushes_per_round = 4096;
    using Clock = std::chrono::steady_clock;
    using Nanoseconds = std::chrono::nanoseconds;

    Connection connection;
    auto manager = take(detail::BusManager::create());
    auto message = make_message<Frame>();
    std::cout << "register_ns,push_batch_ns,close_ns,shared_bytes\n";

    for (unsigned round = 0; round < warmup_rounds + measured_rounds; ++round) {
        const auto start = Clock::now();
        auto publisher = take(client_request(*manager, connection, owner, [&] {
            return connection.client->advertise<Frame>("cost/eager", {fixture_slots, message_bytes});
        }));
        const auto registered = Clock::now();

        for (unsigned sample = 0; sample < pushes_per_round; ++sample) {
            ok(publisher.push(*message));
        }
        const auto published = Clock::now();
        const auto stats = publisher.stats();
        check(stats.published == pushes_per_round, "missing Eager publications without readers");

        const auto closing = Clock::now();
        auto pending = std::async(std::launch::async, [&] { return publisher.close(); });
        process_release(*manager, connection, owner, detail::ClosePublisher);
        ok(pending.get());
        const auto closed = Clock::now();

        if (round >= warmup_rounds) {
            std::cout << std::chrono::duration_cast<Nanoseconds>(registered - start).count() << ','
                      << std::chrono::duration_cast<Nanoseconds>(published - registered).count() << ','
                      << std::chrono::duration_cast<Nanoseconds>(closed - closing).count() << ','
                      << stats.shared_bytes << '\n';
        }
    }
    manager->exited(owner);
    ok(manager->drain_until(deadline()));
}

void test_shared_budget() {
    Connection connection;
    constexpr std::uint64_t owner = 51;
    bus::Limits limits;
    limits.subscribers_per_topic = fixture_readers;
    const auto ring_bytes = detail::RingBuffer::control_bytes(fixture_slots, fixture_readers) +
        fixture_slots * message_bytes;
    const auto exact = ring_bytes + sizeof(detail::SharedWord);
    std::atomic<std::uint64_t> budget{exact - 1};
    std::atomic<std::size_t> reads{0};
    std::atomic<bool> unavailable{false};
    std::atomic<bool> lower_after_read{false};
    auto manager = take(detail::BusManager::create(limits, {}, {}, {}, [&]() -> Result<std::uint64_t> {
        ++reads;
        if (unavailable.load()) {
            return std::unexpected(Error{osal::ErrorCode::PermissionDenied, osal::ErrorOperation::OpenSharedMemory});
        }

        const auto current = budget.load();
        if (lower_after_read.exchange(false)) {
            budget.store(1);
        }
        return current;
    }));
    const auto advertise = [&](std::string topic) {
        return client_request(*manager, connection, owner, [&] {
            return connection.client->advertise<Frame>(topic, {fixture_slots, message_bytes});
        });
    };
    const auto subscribe = [&](std::string topic) {
        return client_request(*manager, connection, owner, [&] {
            return connection.client->subscribe<Frame>(topic);
        });
    };
    const auto close = [&](auto& endpoint, std::uint16_t operation) {
        auto pending = std::async(std::launch::async, [&] { return endpoint.close(); });
        process_release(*manager, connection, owner, operation);
        ok(pending.get());
    };
    auto short_budget = advertise("budget/live");
    check(!short_budget && short_budget.error().is(bus::ErrorCode::ResourceExhausted), "one byte short rejects allocation");
    auto empty = take(client_request(*manager, connection, owner, [&] { return connection.client->list_topics(); }));
    check(empty.topics.empty(), "quota rejection does not leave a Topic");
    budget.store(exact);
    lower_after_read.store(true);
    const auto before = reads.load();
    auto publisher = take(advertise("budget/live"));
    check(reads.load() == before + 1, "counter and ring use one admission snapshot");
    auto subscriber = take(subscribe("budget/live"));
    check(reads.load() == before + 1, "existing Topic subscriber requires no new shared budget");
    auto message = make_message<Frame>();
    ok(publisher.push(*message));
    take(subscriber.get_last());
    auto denied = advertise("budget/new");
    check(!denied && denied.error().is(bus::ErrorCode::ResourceExhausted), "lowered quota denies only new allocation");
    ok(publisher.push(*message));
    take(subscriber.get_last());

    unavailable.store(true);
    auto failed = advertise("budget/new");
    check(!failed && failed.error().is(bus::ErrorCode::Io) && !failed.error().causes().empty(),
          "budget read failure propagates without unlimited fallback");
    const auto reads_before_release = reads.load();
    close(subscriber, detail::Unsubscribe);
    close(publisher, detail::ClosePublisher);
    check(reads.load() == reads_before_release, "release cannot depend on parameter health");
    unavailable.store(false);
    budget.store(exact);
    auto reused = take(advertise("budget/reused"));
    close(reused, detail::ClosePublisher);

    budget.store(sizeof(detail::SharedWord) - 1);
    auto counter_denied = subscribe("budget/counter");
    check(!counter_denied && counter_denied.error().is(bus::ErrorCode::ResourceExhausted), "counter costs eight bytes");
    budget.store(sizeof(detail::SharedWord));
    auto counter = take(subscribe("budget/counter"));
    close(counter, detail::Unsubscribe);

    budget.store(0);
    auto unlimited = take(advertise("budget/unlimited"));
    close(unlimited, detail::ClosePublisher);
    manager->exited(owner);
    ok(manager->drain_until(deadline()));

    ok(detail::check_shared_budget(UINT64_MAX, 0, 1, bus::ErrorOperation::Advertise));
    ok(detail::check_shared_budget(UINT64_MAX - 1, 1, 0, bus::ErrorOperation::Advertise));
    const auto overflow = detail::check_shared_budget(UINT64_MAX, 1, 0, bus::ErrorOperation::Advertise);
    check(!overflow && overflow.error().is(bus::ErrorCode::ResourceExhausted), "unlimited quota cannot overflow ledger");
    // Small quotas are valid policies even when no allocation fits.
    limits.max_shared_bytes = 1;
    auto tiny = take(detail::BusManager::create(limits));
    ok(tiny->drain_until(deadline()));
}

void test_image_notification_route() {
    Connection writer;
    Connection reader(false, 2);
    auto manager = take(detail::BusManager::create());
    const auto name = detail::shared_name('n');
    auto receiver = take(osal::NotificationReceiver::create(name));
    struct Cleanup {
        const std::string& name;
        ~Cleanup() {
            (void)osal::NotificationReceiver::unlink_name(name);
        }
    } cleanup{name};
    const std::string topic = "images/notification";
    auto publisher = take(client_request(*manager, writer, 1, [&] {
        return writer.client->advertise<Frame>(topic, {.slots = fixture_slots, .max_message_bytes = message_bytes});
    }));
    auto subscriber = take(client_request(*manager, reader, 2, [&] {
        return detail::ImageAccess::subscribe(*reader.client, topic, Frame::schema().hash);
    }, FaultPoint::None, name));
    ok(client_request(*manager, reader, 2, [&] {
        return detail::enable_notifications(detail::ImageAccess::core(subscriber));
    }, FaultPoint::None, name));
    dispatch_page(*manager, writer, 1, take(writer.module->receive_until(deadline())));
    check(publisher.subscriber_count() == 1, "image reader contributes demand before route installation");
    dispatch_page(*manager, writer, 1, take(writer.module->receive_until(deadline())));
    ok(receiver.wait_until(deadline())); // Route installation catch-up hint.
    auto empty = receiver.wait_until(control::Clock::now());
    check(!empty && empty.error().is(osal::ErrorCode::Timeout), "notification was not drained");
    // Drive both asynchronous round trips through the real Session and
    // topology dispatcher. No periodic scan can hide a missing publication.
    const auto advance = [&] {
        ok(detail::RuntimeAccess::progress_control(*reader.client));
        auto request = take(reader.central->receive_until(deadline()));
        check(request.operation == detail::PrepareNotificationFlag, "expected optional flag setup");
        ok(manager->submit(2, "rollback-owner", reader.central, std::move(request), name));
        return receive_response(*manager, reader, 2);
    };
    check(!detail::RuntimeAccess::begin_parallel_scan(*reader.client), "activated before request");
    ok(detail::RuntimeAccess::progress_control(*reader.client));
    auto pending = take(reader.central->receive_until(deadline()));
    check(pending.operation == detail::PrepareNotificationFlag, "missing initial request");
    ok(manager->submit(2, "rollback-owner", reader.central, std::move(pending), name));
    auto retired_reply = receive_response(*manager, reader, 2);
    detail::RuntimeAccess::end_parallel_scans(*reader.client);
    ok(detail::RuntimeAccess::receive(*reader.client, std::move(retired_reply)));
    check(!detail::RuntimeAccess::notification_diagnostics(*reader.client).degraded,
          "retired request must not degrade the Host");
    // Wait past the earliest retry, then prove only new demand starts setup.
    std::this_thread::sleep_for(config::notification_retry_interval);
    ok(detail::RuntimeAccess::progress_control(*reader.client));
    constexpr auto quiet_window = 50ms;
    auto idle = reader.central->receive_until(control::Clock::now() + quiet_window);
    check(!idle && idle.error().is(control::ErrorCode::Timeout), "retried without callbacks");
    check(!detail::RuntimeAccess::begin_parallel_scan(*reader.client), "retired request activated");
    ok(detail::RuntimeAccess::receive(*reader.client, advance()));
    check(!detail::RuntimeAccess::begin_parallel_scan(*reader.client), "activated before confirmation");
    auto confirmation = advance();
    dispatch_page(*manager, writer, 1, take(writer.module->receive_until(deadline())));

    auto value = make_message<Frame>();
    value->data().sequence = 51;
    const auto publish_direct = [&] {
        const auto before = notification_calls.load();
        ok(publisher.push(*value));
        ok(receiver.wait_until(deadline()));
        check(notification_calls.load() == before + 1, "suppressed a direct notification");
        auto batch = take(detail::capture(detail::ImageAccess::core(subscriber)));
        auto image = take(detail::read_image_batch(detail::ImageAccess::core(subscriber), batch));
        check(take(Frame::from_bytes(image->image.bytes()))->data().sequence.get() == 51,
              "notified image payload was not dispatchable");
    };
    // The sender already has a mapping while the last reply is delayed.
    publish_direct();
    publish_direct();
    ok(detail::RuntimeAccess::receive(*reader.client, std::move(confirmation)));
    publish_direct();
    const auto scan = [&] {
        check(detail::RuntimeAccess::begin_parallel_scan(*reader.client), "missing confirmed flag");
    };
    scan();
    publish_direct();
    auto before = notification_calls.load();
    auto loan = take(publisher.get_next());
    check(notification_calls.load() == before, "reservation notified an uncommitted loan");
    ok(publisher.commit(loan));
    check(notification_calls.load() == before, "commit did not share push notification");
    scan();
    auto next_loan = take(publisher.get_next());
    ok(publisher.commit(next_loan));
    ok(receiver.wait_until(deadline()));
    check(notification_calls.load() == before + 1, "first loan commit did not wake receiver");

    // Advertise after confirmation. The complete route response still fits
    // its original wire budget. Its optional target arrives on a later page.
    Connection late;
    auto newcomer = take(client_request(*manager, late, 3, [&] {
        return late.client->advertise<Frame>(topic, {.slots = fixture_slots, .max_message_bytes = message_bytes});
    }));
    ok(receiver.wait_until(deadline()));
    ok(newcomer.push(*value));
    ok(receiver.wait_until(deadline()));
    dispatch_page(*manager, late, 3, take(late.module->receive_until(deadline())));
    scan();
    const auto initial = notification_calls.load();
    ok(newcomer.push(*value));
    ok(publisher.push(*value));
    check(notification_calls.load() - initial == 1, "two Publishers issued duplicate OS notifications");
    ok(receiver.wait_until(deadline()));

    // A sender failure must not consume the next round or fake recovery.
    scan();
    failed_notification_owner.store(2);
    ok(publisher.push(*value));
    failed_notification_owner.store(0);
    before = notification_calls.load();
    ok(newcomer.push(*value));
    check(notification_calls.load() == before, "failed sender cleared the claim");
    check(detail::RuntimeAccess::notification_diagnostics(*writer.client).degraded, "missing send failure");
    auto lost = receiver.wait_until(control::Clock::now() + quiet_window);
    check(!lost && lost.error().is(osal::ErrorCode::Timeout), "failed sender unexpectedly signalled");
    scan();
    ok(newcomer.push(*value));
    ok(receiver.wait_until(deadline()));
    ok(publisher.push(*value));
    ok(receiver.wait_until(deadline()));
    check(!detail::RuntimeAccess::notification_diagnostics(*writer.client).degraded, "retry did not recover");

    // Hold the previous owner between its claim and its OS call. Its late
    // failure must not clear a claim obtained by a different writer since then.
    scan();
    std::promise<void> claimed;
    std::promise<void> release;
    auto resume = release.get_future();
    auto entered = claimed.get_future();
    auto delayed = std::async(std::launch::async, [&] {
        detail::testing::before_notification = [&] {
            claimed.set_value();
            check(resume.wait_for(operation_timeout) == std::future_status::ready, "stalled notification gate");
        };
        auto message = make_message<Frame>();
        return publisher.push(*message);
    });
    check(entered.wait_for(operation_timeout) == std::future_status::ready, "writer did not claim");
    before = notification_calls.load();
    ok(newcomer.push(*value));
    check(notification_calls.load() == before, "second writer missed pending claim");
    scan();
    ok(newcomer.push(*value));
    ok(receiver.wait_until(deadline()));
    failed_notification_owner.store(2);
    release.set_value();
    auto published = delayed.get();
    failed_notification_owner.store(0);
    ok(std::move(published));
    before = notification_calls.load();
    ok(newcomer.push(*value));
    check(notification_calls.load() == before, "late failure overwrote next round's claim");

    detail::RuntimeAccess::end_parallel_scans(*reader.client);
    before = notification_calls.load();
    ok(newcomer.push(*value));
    ok(publisher.push(*value));
    check(notification_calls.load() == before + 2, "suppression survived coordinator retirement");
    scan();
    before = notification_calls.load();
    ok(newcomer.push(*value));
    ok(publisher.push(*value));
    check(notification_calls.load() == before + 1, "coalescing did not resume");
    detail::RuntimeAccess::end_parallel_scans(*reader.client);
}

void test_flag_recovery() {
    constexpr std::uint64_t owner = 17;
    auto journal = std::make_shared<CounterJournal>(CounterFault::Reserve);
    std::optional<detail::NameCleanupFailure> cleanup;
    auto refused = detail::NotificationFlagMapping::create(owner, journal, cleanup);
    check(!refused && !journal->reserved && !cleanup, "failed reservation must not leave cleanup work");

    auto totals = std::make_shared<detail::NotificationTotals>();
    {
        detail::NotificationFlagWriter writer(owner, totals);
        ok(writer.install(journal->name));
        check(totals->value.degraded && totals->value.failures == 1, "missing optional map not diagnosed");
        journal->fault = CounterFault::None;
        auto mapping = take(detail::NotificationFlagMapping::create(owner, journal, cleanup));
        mapping->flag().begin_scan();
        writer.reopen(Deadline{});
        check(writer.should_notify() && writer.should_notify() && totals->value.degraded, "premature retry");
        writer.reopen(control::Clock::now() + config::notification_retry_interval);
        check(writer.should_notify() && !writer.should_notify() && !totals->value.degraded &&
              totals->value.recoveries == 1, "recovered map did not resume coalescing");
    }
    check(journal->retire_calls == 1, "flag ownership must retire exactly once");
}

void process_release(detail::BusManager& manager, Connection& connection, std::uint64_t owner,
                     std::uint16_t operation) {
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto event = take(connection.central->receive_until(deadline()));
    check(event.kind == control::Kind::Request && event.operation == detail::ReleaseBatch, "expected release batch");
    control::Reader reader(event.payload);
    check(reader.u32() == 1 && reader.u32() == operation, "expected single release kind");
    ok(manager.submit(owner, "rollback-owner", connection.central, std::move(event)));
    ok(manager.drain_until(deadline()));
    ok(detail::RuntimeAccess::receive(*connection.client, receive_response(manager, connection, owner)));
}

void test_topic_limit_read_failure() {
    Connection connection;
    constexpr std::uint64_t owner = 33;
    const Error read_error{osal::ErrorCode::PermissionDenied, osal::ErrorOperation::OpenSharedMemory};
    std::atomic<bool> unavailable{false};
    auto manager = take(detail::BusManager::create({}, {}, {}, [&]() -> Result<std::uint32_t> {
        if (unavailable.load()) {
            return std::unexpected(read_error);
        }

        return 0;
    }));
    auto subscribe = [&](std::string name) {
        return client_request(*manager, connection, owner, [&] {
            return connection.client->subscribe<Frame>(std::move(name));
        });
    };
    auto original = take(subscribe("limit/original"));
    unavailable.store(true);
    auto same = take(subscribe("limit/original"));
    auto rejected = subscribe("limit/new");
    check(!rejected && rejected.error().is(bus::ErrorCode::Io) &&
          rejected.error().is_operation(bus::ErrorOperation::CreateTopic) &&
          rejected.error().causes().size() == 1 && rejected.error().causes().front() == read_error.record(),
          "a failed limit lookup rejects the new name and preserves the cause");
    unavailable.store(false);
    auto retry = take(subscribe("limit/new"));
}

void test_publisher_defaults() {
    Connection connection;
    constexpr std::uint64_t owner = 31;
    constexpr std::uint32_t initial_slots = 3;
    constexpr std::uint32_t changed_slots = 4;
    constexpr std::uint64_t changed_bytes = 2048;
    std::atomic<std::uint32_t> slots{initial_slots};
    std::atomic<std::uint64_t> bytes{message_bytes};
    std::atomic<std::size_t> reads{0};
    std::atomic<bool> failed{false};
    auto manager = take(detail::BusManager::create({}, {}, [&]() -> Result<detail::PublisherDefaults> {
        ++reads;
        if (failed.load()) {
            return std::unexpected(Error{osal::ErrorCode::PermissionDenied, osal::ErrorOperation::OpenSharedMemory});
        }

        return detail::PublisherDefaults{slots.load(), bytes.load()};
    }));
    const auto advertise = [&](std::string name, bus::PublisherOptions options = {}) {
        return client_request(*manager, connection, owner, [&] {
            return connection.client->advertise<Frame>(std::move(name), options);
        });
    };
    auto original = take(advertise("defaults/original"));
    check(original.stats().requested_slots == initial_slots && original.stats().max_message_bytes == message_bytes,
          "omitted options resolve at registration");

    slots.store(changed_slots);
    bytes.store(changed_bytes);
    auto bytes_only = take(advertise("defaults/bytes", {.max_message_bytes = message_bytes}));
    auto slots_only = take(advertise("defaults/slots", {.slots = initial_slots}));
    check(bytes_only.stats().effective_slots == changed_slots && bytes_only.stats().max_message_bytes == message_bytes,
          "explicit bytes retain dynamic default slots");
    check(slots_only.stats().effective_slots == initial_slots && slots_only.stats().max_message_bytes == changed_bytes,
          "explicit slots retain dynamic default bytes");
    check(original.stats().effective_slots == initial_slots && original.stats().max_message_bytes == message_bytes,
          "changing defaults never resizes an existing ring");

    const auto reads_before_explicit = reads.load();
    failed.store(true);
    auto explicit_options = take(advertise("defaults/explicit", {.slots = 1, .max_message_bytes = message_bytes}));
    check(explicit_options.stats().requested_slots == 1 && explicit_options.stats().effective_slots == 2,
          "explicit one-slot request keeps its original statistics and two-slot minimum");
    auto local = make_message<Frame>();
    ok(explicit_options.push(*local));
    check(reads.load() == reads_before_explicit, "explicit options and publications never read Param");

    const auto invalid_slots = advertise("defaults/zero-slots", {.slots = 0});
    const auto invalid_bytes = advertise("defaults/zero-bytes", {.max_message_bytes = 0});
    const auto oversized_bytes = advertise("defaults/oversized-bytes",
        {.max_message_bytes = UINT64_MAX});
    check(!invalid_slots && invalid_slots.error().is(bus::ErrorCode::InvalidArgument) &&
          !invalid_bytes && invalid_bytes.error().is(bus::ErrorCode::InvalidArgument) &&
          !oversized_bytes && oversized_bytes.error().is(bus::ErrorCode::InvalidArgument),
          "invalid explicit dimensions never resolve defaults");
    check(reads.load() == reads_before_explicit, "invalid explicit fields fail before consulting defaults");

    const auto unavailable = advertise("defaults/unavailable");
    check(!unavailable && unavailable.error().is(bus::ErrorCode::Io) &&
          unavailable.error().is_operation(bus::ErrorOperation::Advertise) &&
          unavailable.error().causes().size() == 1 &&
          unavailable.error().causes().front().domain == ErrorDomain::Osal,
          "default-source failure retains the public Bus operation and its cause");
    failed.store(false);
    auto retried = take(advertise("defaults/unavailable"));
    check(retried.stats().effective_slots == changed_slots, "a failed defaults read can be retried");

    // Raw requests have their own monotonically increasing request identity;
    // never reuse Client's authenticated owner with an independent counter.
    Connection malformed_connection;
    constexpr std::uint64_t malformed_owner = owner + 1;
    auto malformed = [&](control::Bytes payload) {
        const auto before = reads.load();
        auto result = manager_request(*manager, malformed_connection, malformed_owner,
            detail::Advertise, std::move(payload));
        check(!result && result.error().is(bus::ErrorCode::InvalidArgument), "malformed options rejected");
        check(reads.load() == before, "malformed input must not read or repair defaults");
    };
    control::Bytes prefix;
    ok(control::put_string(prefix, "defaults/malformed"));
    control::put_u64(prefix, Frame::schema().hash);
    malformed(prefix);
    auto unknown = prefix;
    constexpr auto unknown_flag = detail::publisher_options_mask + 1;
    control::put_u32(unknown, unknown_flag);
    malformed(std::move(unknown));
    auto truncated = prefix;
    control::put_u32(truncated, detail::publisher_options_mask);
    control::put_u32(truncated, fixture_slots);
    malformed(std::move(truncated));
    auto trailing = prefix;
    control::put_u32(trailing, 0);
    control::put_u32(trailing, fixture_slots);
    malformed(std::move(trailing));
    for (const auto old_operation : {std::uint16_t{0x0201}, std::uint16_t{0x0301}}) {
        const auto rejected = manager->submit(malformed_owner, "fixture", malformed_connection.central,
            {control::Kind::Request, detail::message_bus_domain, old_operation,
             malformed_connection.next_request++, prefix});
        check(!rejected && rejected.error().is(bus::ErrorCode::Protocol), "old option wire is never reinterpreted");
    }
    // Every handle is local and idle before simulating confirmed owner exit.
    manager->exited(owner);
    manager->exited(malformed_owner);
    ok(manager->drain_until(deadline()));
}

void test_topic_discovery() {
    Connection publisher;
    auto manager = take(detail::BusManager::create());
    constexpr std::uint64_t publisher_owner = 201;
    constexpr std::uint64_t reader_owner = 202;
    constexpr std::size_t topic_count = detail::topics_per_page + 3;
    for (std::size_t index = 0; index < topic_count; ++index) {
        (void)register_publisher(*manager, publisher, publisher_owner, "discovery/" + std::to_string(index));
    }
    Connection reader;
    auto first = take(client_request(*manager, reader, reader_owner, [&] { return reader.client->list_topics(); }));
    check(first.topics.size() == detail::topics_per_page && !first.next.empty(), "discovery has bounded pages");
    auto second = take(client_request(*manager, reader, reader_owner, [&] { return reader.client->list_topics(first.next); }));
    check(first.topics.size() + second.topics.size() == topic_count && second.next.empty(), "complete discovery traversal");
    check(second.topics.front().name > first.topics.back().name && second.topics.front().schema == Frame::schema().hash,
        "ordered typed discovery metadata");
    manager->exited(publisher_owner);
    ok(manager->drain_until(deadline()));
    auto empty = take(client_request(*manager, reader, reader_owner, [&] { return reader.client->list_topics(); }));
    check(empty.topics.empty(), "retired topics disappear");
    manager->exited(reader_owner);
    ok(manager->drain_until(deadline()));
}

void test_malformed_discovery() {
    for (int mode = 0; mode < 3; ++mode) {
        Connection connection;
        auto request = std::async(std::launch::async, [&] { return connection.client->list_topics(); });
        const auto frame = take(connection.central->receive_until(deadline()));
        control::Bytes body;
        control::put_u32(body, mode == 0 ? detail::topics_per_page + 1 : 1);
        if (mode != 0) {
            ok(control::put_string(body, "topic"));
            control::put_u64(body, Frame::schema().hash);
            control::put_u32(body, 1);
            if (mode == 2) {
                ok(control::put_string(body, "non-progressing-cursor"));
            }
        }
        connection.reply(frame, std::move(body));
        auto result = request.get();
        check(!result && result.error().is(bus::ErrorCode::Protocol), "reject malformed discovery pages");
    }
}

void test_client_topic_separators() {
    std::size_t sends = 0;
    auto client = take(detail::RuntimeAccess::create(detail::ControlTransport{
        [&](control::Frame) -> Result<void> {
            ++sends;
            // Fail immediately if validation accidentally lets a request escape.
            return std::unexpected(make_error(control::ErrorCode::Closed, control::ErrorOperation::Send));
        },
        [] {}
    }));

    for (const auto* name : {"camera.frames", ".frames", "camera.", "camera/frames.raw"}) {
        auto published = client->advertise<Frame>(name);
        check(!published && published.error().is(bus::ErrorCode::InvalidArgument) &&
                  published.error().is_operation(bus::ErrorOperation::Advertise),
              "client must reject dotted publication names");
        auto subscribed = client->subscribe<Frame>(name);
        check(!subscribed && subscribed.error().is(bus::ErrorCode::InvalidArgument) &&
                  subscribed.error().is_operation(bus::ErrorOperation::Subscribe),
              "client must reject dotted subscription names");
    }

    check(sends == 0, "invalid topic names must not send registration requests");
    detail::RuntimeAccess::shutdown(*client);
}

void test_manager_topic_separators() {
    Connection connection;
    constexpr std::uint64_t owner = 1;
    bus::Limits limits;
    limits.max_topics = 1;
    limits.publishers_per_topic = 1;
    limits.subscribers_per_topic = 1;
    limits.max_shared_bytes = detail::RingBuffer::control_bytes(fixture_slots, 1) +
                              detail::RingBuffer::slot_stride(message_bytes) * fixture_slots +
                              sizeof(detail::SharedWord);
    auto manager = take(detail::BusManager::create(limits));

    // Bypass Client validation with real wire requests. Exact limits reveal any
    // registry, ID or shared-budget mutation left by a rejected request.
    for (const auto operation : {detail::Advertise, detail::Subscribe}) {
        for (const auto* name : {"camera.frames", ".frames", "camera.", "camera/frames.raw"}) {
            control::Bytes payload;
            ok(control::put_string(payload, name));
            control::put_u64(payload, Frame::schema().hash);
            if (operation == detail::Advertise) {
                control::put_u32(payload, detail::publisher_slots_present | detail::publisher_bytes_present);
                control::put_u32(payload, fixture_slots);
                control::put_u64(payload, message_bytes);
            } else {
                control::put_u32(payload, 0);
            }

            auto result = manager_request(*manager, connection, owner, operation, std::move(payload));
            const auto expected = operation == detail::Advertise ? bus::ErrorOperation::Advertise
                                                                : bus::ErrorOperation::Subscribe;
            check(!result && result.error().is(bus::ErrorCode::InvalidArgument) &&
                      result.error().is_operation(expected),
                  "manager must reject dotted topic names with the caller operation");
        }
    }

    const auto publisher = register_publisher(*manager, connection, owner, "camera/frames");
    check(publisher.id == 1, "rejected names must not consume publisher IDs");
    const auto subscriber = register_subscriber(*manager, connection, owner, "camera/frames");
    check(subscriber.reader == 0 && subscriber.descriptor.id == publisher.id,
          "rejected names must not consume subscription capacity");
    manager->exited(owner);
    ok(manager->drain_until(deadline()));
}

void test_notification_topology() {
    Connection writer;
    Connection reader;
    auto manager = take(detail::BusManager::create());
    const auto name = detail::shared_name('n');
    const auto subscribe = [&](const std::string& topic) {
        control::Bytes payload;
        ok(control::put_string(payload, topic));
        control::put_u64(payload, Frame::schema().hash);
        control::put_u32(payload, 0);
        auto response = take(manager_request(*manager, reader, 2, detail::Subscribe, std::move(payload), name));
        control::Reader decoded(response);
        const auto id = decoded.u64();
        const auto count = decoded.u32();
        for (std::uint32_t index = 0; index < count; ++index) {
            (void)detail::decode_attachment(decoded);
        }
        check(decoded.done(), "subscription response consumed");
        return id;
    };
    const auto mutate = [&](std::uint16_t operation, std::uint64_t id) {
        control::Bytes payload;
        control::put_u64(payload, id);
        take(manager_request(*manager, reader, 2, operation, std::move(payload), name));
    };
    const auto route_event = [&](const control::Frame& event, std::uint64_t publisher, std::uint32_t count) {
        check(event.operation == detail::NotificationRoutesChanged, "dedicated route event");
        control::Reader decoded(event.payload);
        check(decoded.u64() == publisher && decoded.u32() == count, "route belongs to the current Publisher");
        if (count) {
            check(decoded.u64() == 2 && decoded.string() == name, "route uses central-approved generation/name");
        }
        check(decoded.done(), "one destination per Module, not per subscription");
    };
    const auto publication = register_publisher(*manager, writer, 1, "routes");
    const auto count_event = [&](const control::Frame& event, std::uint32_t expected) {
        check(event.operation == detail::SubscriberCountChanged, "separate count delta");
        control::Reader decoded(event.payload);
        check(decoded.u64() == publication.id && decoded.u32() == expected && decoded.done(),
              "count includes every endpoint regardless of its notification route");
    };
    const auto first = subscribe("routes");
    count_event(receive_single_change(*manager, writer, 1), 1);
    mutate(detail::EnableNotifications, first);
    route_event(receive_single_change(*manager, writer, 1), publication.id, 1);
    const auto second = subscribe("routes");
    count_event(receive_single_change(*manager, writer, 1), 2);
    mutate(detail::EnableNotifications, second);
    const auto get_last_only = subscribe("routes");
    count_event(receive_single_change(*manager, writer, 1), 3);
    mutate(detail::Unsubscribe, first);
    count_event(receive_single_change(*manager, writer, 1), 2);
    mutate(detail::Unsubscribe, second);
    // The last callback removes its route, but one pull reader still exists.
    const auto changes = receive_changes(*manager, writer, 1);
    check(changes.size() == 2, "closing last callback changes both demand and routes");
    count_event(changes[0], 1);
    route_event(changes[1], publication.id, 0);
    mutate(detail::Unsubscribe, get_last_only);
    count_event(receive_single_change(*manager, writer, 1), 0);
    const auto early = subscribe("sub-first");
    mutate(detail::EnableNotifications, early);
    const auto early_publication = register_publisher(*manager, writer, 1, "sub-first", 1);
    auto early_ring = take(detail::RingBuffer::open(early_publication, false));
    detail::shared_store(early_ring->reader(0).token, 1);
    check(receive_single_change(*manager, reader, 2).operation == detail::Attach,
        "subscriber-first route accompanies ordinary source attachment");
    arm(FaultPoint::NotificationRoutesEncode);
    manager->exited(2);
    ok(manager->drain_until(deadline()));
    check(fault_hit.load(), "route encoding failure injected during owner cleanup");
    check(detail::shared_load(early_ring->reader(0).token) == 0,
          "notification failure cannot prevent confirmed-exit reader cleanup");
    manager->exited(1);
    ok(manager->drain_until(deadline()));
}

void test_notification_capacity() {
    Connection connection;
    bus::Limits limits;
    limits.subscribers_per_topic = detail::maximum_ring_buffer_readers;
    auto manager = take(detail::BusManager::create(limits));
    std::vector<std::pair<std::uint64_t, std::uint64_t>> registrations;
    bool rejected = false;
    const auto request_id = [&](std::uint64_t owner, std::uint16_t operation, std::uint64_t id) {
        control::Bytes body;
        control::put_u64(body, id);
        return manager_request(*manager, connection, owner, operation, std::move(body), std::string(24, 'n'));
    };
    // Reuse the test transport for many authenticated owner identities. No native
    // endpoints or child processes are needed to test central wire admission.
    for (std::uint64_t owner = 1; owner <= limits.subscribers_per_topic; ++owner) {
        control::Bytes body;
        ok(control::put_string(body, "bounded-routes"));
        control::put_u64(body, Frame::schema().hash);
        control::put_u32(body, 0);
        auto response = take(manager_request(*manager, connection, owner, detail::Subscribe,
            std::move(body), std::string(24, 'n')));
        control::Reader decoded(response);
        const auto id = decoded.u64();
        check(decoded.u32() == 0 && decoded.done(), "empty topic subscriber");
        auto enabled = request_id(owner, detail::EnableNotifications, id);
        if (!enabled) {
            check(enabled.error().is(bus::ErrorCode::CapacityExceeded), "oversized route list is rejected before mutation");
            const auto [first_owner, first_id] = registrations.front();
            take(request_id(first_owner, detail::Unsubscribe, first_id));
            take(request_id(owner, detail::EnableNotifications, id));
            rejected = true;
            registrations.emplace_back(owner, id);
            break;
        }
        registrations.emplace_back(owner, id);
    }
    check(rejected, "route wire ceiling reached before reader ceiling");
    for (const auto& [owner, id] : registrations) {
        manager->exited(owner);
    }
    ok(manager->drain_until(deadline()));
}

void test_release_confirmation(bool break_session) {
    Connection connection;
    std::vector<bus::Subscriber<Frame>> subscribers;
    for (std::size_t index = 0; index <= detail::maximum_releases_per_batch; ++index) {
        auto subscribing = std::async(std::launch::async, [&] {
            return connection.client->subscribe<Frame>("release-order");
        });
        connection.reply(take(connection.central->receive_until(deadline())), subscription(index + 1));
        subscribers.push_back(take(subscribing.get()));
    }

    auto last = std::move(subscribers.back());
    subscribers.pop_back();
    subscribers.clear();
    auto closing = std::async(std::launch::async, [&] { return last.close(); });
    auto first = take(connection.central->receive_until(deadline()));
    control::Reader reader(first.payload);
    check(first.operation == detail::ReleaseBatch && reader.u32() == detail::maximum_releases_per_batch,
          "clear sends one bounded batch before explicit close");
    // Container element destruction order is unspecified. Each retired identity appears exactly once.
    std::array<bool, detail::maximum_releases_per_batch> seen{};
    for (std::size_t index = 0; index < seen.size(); ++index) {
        check(reader.u32() == detail::Unsubscribe, "release kind");
        const auto id = reader.u64();
        check(id > 0 && id <= seen.size() && !seen[id - 1], "only cleared identities in the first batch");
        seen[id - 1] = true;
    }
    check(reader.done(), "no trailing fields");
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    check(closing.wait_for(0s) != std::future_status::ready, "a write to the socket is not completion");

    if (break_session) {
        detail::RuntimeAccess::shutdown(*connection.client);
        const auto result = closing.get();
        check(!result && result.error().is(bus::ErrorCode::Closed), "disconnect wakes unconfirmed close");
        return;
    }

    connection.reply(first, {});
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto second = take(connection.central->receive_until(deadline()));
    control::Reader tail(second.payload);
    check(second.operation == detail::ReleaseBatch && second.request > first.request &&
          tail.u32() == 1 && tail.u32() == detail::Unsubscribe &&
          tail.u64() == seen.size() + 1 && tail.done(), "later close follows clear exactly once");
    check(closing.wait_for(0s) != std::future_status::ready, "close waits for its own batch");
    connection.reply(second, {});
    ok(closing.get());
    auto repeated = last.close();
    check(!repeated && repeated.error().is(bus::ErrorCode::Closed), "closed handle cannot replay release");
}

void test_release_backpressure() {
    Connection connection(true);
    constexpr std::uint64_t id = 1;
    auto subscribing = std::async(std::launch::async, [&] {
        return connection.client->subscribe<Frame>("backpressure");
    });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(id));
    std::optional handle{take(subscribing.get())};
    handle.reset();

    ok(detail::RuntimeAccess::progress_control(*connection.client));
    check(!take(connection.central->try_receive()), "rejected send never reached the wire");
    connection.expect_release(detail::Unsubscribe, id);
    check(connection.module->state() == control::State::Open, "retry keeps session open");
}

void test_release_fence() {
    Connection connection;
    auto subscribe = [&](std::uint64_t id) {
        auto call = std::async(std::launch::async, [&] {
            return connection.client->subscribe<Frame>("fence");
        });
        connection.reply(take(connection.central->receive_until(deadline())), subscription(id));
        return take(call.get());
    };
    std::optional first{subscribe(1)};
    std::optional second{subscribe(2)};
    first.reset();
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto batch = take(connection.central->receive_until(deadline()));
    std::promise<void> waiting;
    auto entered = waiting.get_future();
    auto query = std::async(std::launch::async, [&] {
        // MSVC can reuse an async worker. Remove the hook before the promise leaves scope.
        struct ResetHook {
            ~ResetHook() {
                detail::testing::before_release_wait = {};
            }
        } reset;
        detail::testing::before_release_wait = [&] { waiting.set_value(); };
        return connection.client->list_topic_connections({}, deadline());
    });
    check(entered.wait_until(deadline()) == std::future_status::ready, "query reached release fence");
    second.reset();
    connection.reply(batch, {});

    // Leave the later release unconfirmed. An older query must already be allowed to send.
    auto request = take(connection.central->receive_until(deadline()));
    check(request.operation == detail::ListTopicConnections, "new retirements cannot extend earlier fence");
    connection.reply(request, take(detail::encode_connections({})));
    (void)take(query.get());
    connection.expect_release(detail::Unsubscribe, 2);
}

// The only application traffic on the paused reader Session is topology. Pace
// the writer on independent registration replies so the reader's own queue fills.
void test_paused_topology(bool attaching, std::size_t topic_count, bool mutate_snapshot = false, bool exhaust_history = false) {
    Connection writer;
    Connection reader;
    auto manager = take(detail::BusManager::create());
    constexpr std::uint64_t writer_mid = 1;
    constexpr std::uint64_t reader_mid = 2;
    std::vector<bus::Subscriber<Frame>> subscriptions;
    std::vector<std::uint64_t> publisher_ids;
    std::vector<std::string> topics;
    for (std::size_t index = 0; index < topic_count; ++index) {
        auto topic = "pressure/topic" + std::to_string(index);
        if (!attaching) {
            publisher_ids.push_back(register_publisher(*manager, writer, writer_mid, topic).id);
        }

        auto subscribed = client_request(*manager, reader, reader_mid, [&] {
            return reader.client->subscribe<Frame>(topic);
        });
        subscriptions.push_back(take(std::move(subscribed)));
        topics.push_back(std::move(topic));
    }

    auto sources = [&] {
        std::set<std::uint64_t> ids;
        for (const auto& source : detail::RuntimeAccess::inspect_attachments(*reader.client)) {
            ids.insert(source.descriptor.id);
        }
        return ids;
    };
    check(sources() == std::set(publisher_ids.begin(), publisher_ids.end()), "unexpected starting topology");

    // Hold back application reads across the entire burst; the socket and its
    // heartbeat worker stay live. Each command below has its own central ACK.
    for (std::size_t index = 0; index < topic_count; ++index) {
        if (attaching) {
            publisher_ids.push_back(register_publisher(*manager, writer, writer_mid, topics[index]).id);
        } else {
            control::Bytes release;
            control::put_u32(release, 1);
            control::put_u32(release, detail::ClosePublisher);
            control::put_u64(release, publisher_ids[index]);
            take(manager_request(*manager, writer, writer_mid, detail::ReleaseBatch, std::move(release)));
        }
    }

    // A reply on the writer socket is not a delivery fence on the reader socket.
    // Keep the dispatcher paused for a bounded slow-reader interval; the reactor
    // continues to receive frames and exchange heartbeats throughout.
    constexpr auto slow_reader_interval = 1s;
    const auto resume_at = control::Clock::now() + slow_reader_interval;
    while (reader.module->state() == control::State::Open && control::Clock::now() < resume_at) {
        std::this_thread::sleep_until((std::min)(resume_at, control::Clock::now() + heartbeat_interval));
    }

    std::set<std::uint64_t> expected = attaching
        ? std::set(publisher_ids.begin(), publisher_ids.end()) : std::set<std::uint64_t>{};
    if (mutate_snapshot) {
        // A Publisher with no local reader must not enter this Host's snapshot.
        register_publisher(*manager, writer, writer_mid, "unrelated/not-visible");
    }
    const auto end = deadline();
    std::size_t delivered = 0;
    bool mutated = false;
    bool saw_snapshot = false;
    std::uint64_t target_revision = topic_count;
    std::set<std::uint64_t> snapshot_sources;
    std::uint64_t snapshot_serial = 0;
    bool replaced = false;
    while (sources() != expected) {
        auto frame = reader.module->receive_until(end);
        if (!frame) {
            std::cerr << (attaching ? "Attach" : "Detach") << " changes=" << topic_count
                      << " delivered=" << delivered << " reader=" << error_to_string(frame.error()) << '\n';
            throw std::runtime_error("paused Host failed before its topology converged");
        }

        auto page = take(detail::decode_topology_page(frame->payload));
        const bool staged_snapshot = page.mode == detail::TopologyMode::Snapshot && !page.final;
        saw_snapshot |= page.mode == detail::TopologyMode::Snapshot;
        if (mutate_snapshot && page.mode == detail::TopologyMode::Snapshot) {
            if (!page.id.index) {
                replaced = snapshot_serial != 0;
                snapshot_serial = page.id.transfer;
                snapshot_sources.clear();
            }
            ok(detail::visit_topology_records(page.records, [&](auto kind, auto body) -> Result<void> {
                if (kind == detail::Attach) {
                    auto group = take(detail::decode_source_group(body));
                    snapshot_sources.insert(group.publisher.id);
                }
                return {};
            }));
        }
        auto before = sources();
        ok(detail::RuntimeAccess::receive(*reader.client, std::move(*frame)));
        if (staged_snapshot) {
            check(sources() == before, "incomplete snapshot leaked into a Subscriber");
        }
        auto ack = take(reader.central->receive_until(end));
        check(ack.operation == detail::SyncAck, "Host acknowledges applied or staged topology");
        if (mutate_snapshot && staged_snapshot && !mutated) {
            mutated = true;
            auto closed = client_request(*manager, reader, reader_mid, [&] { return subscriptions.back().close(); });
            ok(std::move(closed));
            expected.erase(publisher_ids.back());

            // Register a new reader after the cut, with its own initial sources.
            subscriptions.push_back(take(client_request(*manager, reader, reader_mid, [&] {
                return reader.client->subscribe<Frame>("unrelated/not-visible");
            })));
            for (auto id : sources()) {
                expected.insert(id);
            }

            control::Bytes release;
            control::put_u32(release, 1);
            control::put_u32(release, detail::ClosePublisher);
            const auto removed = publisher_ids[std::ranges::max_element(topics) - topics.begin()];
            control::put_u64(release, removed);
            if (exhaust_history) {
                arm(FaultPoint::SnapshotHistory);
            }
            take(manager_request(*manager, writer, writer_mid, detail::ReleaseBatch, std::move(release)));
            expected.erase(removed);
            ++target_revision;
        }
        ok(manager->submit(reader_mid, "fixture", reader.central, std::move(ack)));
        ++delivered;
    }
    ok(manager->drain_until(end));
    auto status = manager->topology_status(reader_mid);
    check(replaced == exhaust_history, "replace only the snapshot whose undo storage failed");
    if (mutate_snapshot && !exhaust_history) {
        check(snapshot_sources == std::set(publisher_ids.begin(), publisher_ids.end()),
              "frozen snapshot leaked an unrelated source or lost a subsequently retired Publisher");
    }
    check(!mutate_snapshot || mutated, "mutation must occur between two snapshot pages");
    check(topic_count <= config::message_bus_topology_history_records || saw_snapshot, "overflow must use a snapshot");
    check(status && status->target == target_revision && status->applied == status->target,
          "same generation reached the final revision without more registrations");
    check(reader.module->state() == control::State::Open, "reader lost its Session");
}

void test_topology_admission_retry() {
    Connection writer;
    Connection reader;
    auto manager = take(detail::BusManager::create());
    std::atomic<bool> reject_receipt{true};
    detail::ControlTransport transport;
    transport.generation = 2;
    transport.send = [&](control::Frame frame) -> Result<void> {
        if (frame.operation == detail::SyncAck && reject_receipt.exchange(false)) {
            return std::unexpected(Error{control::ErrorCode::Backpressure, control::ErrorOperation::Send});
        }
        return reader.module->send(std::move(frame));
    };
    transport.close = [&] { reader.module->close(); };
    reader.client = take(detail::RuntimeAccess::create(std::move(transport)));
    auto sub = take(client_request(*manager, reader, 2, [&] { return reader.client->subscribe<Frame>("admission"); }));
    reject_page.store(true);
    auto pub = register_publisher(*manager, writer, 1, "admission");
    // No further command reaches the Bus. Its worker must retry the rejected page.
    auto page = take(reader.module->receive_until(deadline()));
    check(!reject_page.load() && page.operation == detail::SyncPage, "central retries without another change");
    ok(detail::RuntimeAccess::receive(*reader.client, std::move(page)));
    const auto sources = detail::RuntimeAccess::inspect_attachments(*reader.client);
    check(!reject_receipt.load() && sources.size() == 1 && sources.front().descriptor.id == pub.id,
          "Host committed before its first receipt was rejected");
    auto status = manager->topology_status(2);
    check(status && status->applied == 0 && status->target == 1, "missed receipt is visible as lag");

    // This is the existing watchdog operation, independent of the user's pump.
    ok(detail::RuntimeAccess::progress_control(*reader.client));
    auto ack = take(reader.central->receive_until(deadline()));
    ok(manager->submit(2, "reader", reader.central, std::move(ack)));
    ok(manager->drain_until(deadline()));
    status = manager->topology_status(2);
    check(status && status->applied == 1 && reader.module->state() == control::State::Open,
          "rejected receipt eventually confirmed on the original session");
}

void test_request_after_release_ack(bool expire) {
    std::atomic<unsigned> admitted{0};
    Deadline admission_time{};
    Deadline waited_until{};
    Connection connection;
    detail::ControlTransport observed;
    observed.send = [&](control::Frame frame) {
        const bool subscribing = frame.operation == detail::Subscribe;
        const auto sending_at = control::Clock::now();
        auto result = connection.module->send(std::move(frame));
        if (subscribing && result) {
            admission_time = sending_at;
            ++admitted;
        }
        return result;
    };
    observed.close = [&] { connection.module->close(); };
    connection.client = take(detail::RuntimeAccess::create(std::move(observed)));

    auto subscribe_with_reply = [&](std::uint64_t id) {
        auto call = std::async(std::launch::async, [&] { return connection.client->subscribe<Frame>("expiry"); });
        connection.reply(take(connection.central->receive_until(deadline())), subscription(id));
        return take(call.get());
    };
    std::optional first{subscribe_with_reply(1)};
    first.reset();
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto batch = take(connection.central->receive_until(deadline()));
    check(batch.operation == detail::ReleaseBatch, "expected a real release request");

    std::promise<void> waiting;
    auto entered = waiting.get_future();
    auto next = std::async(std::launch::async, [&] {
        struct ResetHooks {
            ~ResetHooks() {
                detail::testing::before_release_wait = {};
                detail::testing::after_release_wait = {};
            }
        } reset;
        detail::testing::before_release_wait = [&] { waiting.set_value(); };
        if (expire) {
            detail::testing::after_release_wait = [&](Deadline end) {
                // Model a descheduled caller after a real ACK, using its actual request deadline.
                waited_until = end;
                std::this_thread::sleep_until(end);
            };
        }
        return connection.client->subscribe<Frame>("after-ack");
    });
    check(entered.wait_until(deadline()) == std::future_status::ready, "caller did not reach the release fence");
    connection.reply(batch, {});
    if (!expire) {
        connection.reply(take(connection.central->receive_until(deadline())), subscription(2));
        (void)take(next.get());
        check(admitted == 2, "timely ACK must admit exactly one new Subscribe");
        return;
    }

    auto result = next.get();
    check(waited_until != Deadline{} && control::Clock::now() >= waited_until, "late-resume fixture did not run");
    const bool resumed_expired = !result && result.error().is(bus::ErrorCode::Timeout)
        && result.error().is_operation(bus::ErrorOperation::Request);
    check(resumed_expired, "expected Request timeout after release ACK");
    std::cerr << "expired Subscribe admissions=" << admitted.load() - 1
              << " session_open=" << (connection.module->state() == control::State::Open) << '\n';
    if (admitted > 1) {
        check(admission_time >= waited_until, "unexpected Subscribe before the requested delay");
    }
    check(admitted == 1, "transport accepted a new Subscribe after its deadline");
    check(connection.module->state() == control::State::Open, "unsubmitted timeout closed the Session");
    auto retry = std::async(std::launch::async, [&] { return connection.client->subscribe<Frame>("retry"); });
    auto request = take(connection.central->receive_until(deadline()));
    check(request.operation == detail::Subscribe && request.request == batch.request + 1,
          "expired request consumed an ID or sent an unexpected frame");
    connection.reply(request, subscription(2));
    (void)take(retry.get());
}

void test_missing_release_ack() {
    Connection connection;
    auto call = std::async(std::launch::async, [&] { return connection.client->subscribe<Frame>("release"); });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(1));
    std::optional first{take(call.get())};
    first.reset();
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto batch = take(connection.central->receive_until(deadline()));
    check(batch.operation == detail::ReleaseBatch, "expected a pending release batch");

    constexpr auto query_budget = 100ms;
    auto result = connection.client->list_topic_connections({}, control::Clock::now() + query_budget);
    check(!result && result.error().is(bus::ErrorCode::Io) &&
          result.error().is_operation(bus::ErrorOperation::ListTopicConnections), "expected a query failure");
    const Error timeout{bus::ErrorCode::Timeout, bus::ErrorOperation::CloseRegistration};
    const auto causes = result.error().causes();
    check(!causes.empty() && causes.front() == timeout.record(), "expected a release wait timeout");

    connection.reply(batch, {});
    auto retry = std::async(std::launch::async, [&] { return connection.client->list_topic_connections({}, deadline()); });
    auto request = take(connection.central->receive_until(deadline()));
    check(request.request == batch.request + 1 && request.operation == detail::ListTopicConnections,
          "waiting for a missing ACK consumed a request ID");
    connection.reply(request, take(detail::encode_connections({})));
    (void)take(retry.get());
}

void test_submitted_mutation_timeout() {
    Connection connection;
    auto call = std::async(std::launch::async, [&] { return connection.client->subscribe<Frame>("unknown"); });
    auto admitted = take(connection.central->receive_until(deadline()));
    check(admitted.operation == detail::Subscribe, "central did not receive the mutation");
    // Withhold the reply after receipt. The caller cannot tell whether the registration took effect.
    auto result = call.get();
    check(!result && result.error().is(bus::ErrorCode::Timeout) &&
          result.error().is_operation(bus::ErrorOperation::Request), "expected a submitted mutation timeout");
    connection.expect_closed();
}

// BusManager owns the worker that calls this journal. Only inspect or arm it
// between requests, after drain_until has synchronized with that worker.
struct PublisherJournal final : vinc::detail::ResourceNames {
    std::set<std::string> records;
    std::string occupied_name;
    unsigned collide_on = 0;
    unsigned allocations = 0;
    unsigned reject_reserve = 0;
    bool throw_on_reserve = false;
    bool reject_retire = false;
    std::vector<std::string> retired;
    const Error journal_error{osal::ErrorCode::PermissionDenied};

    Result<std::string> reserve() override {
        ++allocations;
        if (allocations == reject_reserve) {
            if (throw_on_reserve) {
                throw std::bad_alloc();
            }
            return std::unexpected(journal_error);
        }
        auto name = allocations == collide_on ? occupied_name : detail::shared_name('r');
        check(records.insert(name).second, "duplicate reservation in test journal");
        return name;
    }

    Result<void> retire(std::string_view name) override {
        retired.emplace_back(name);
        if (reject_retire) {
            return std::unexpected(journal_error);
        }
        check(records.erase(std::string(name)) == 1, "retiring an unknown test reservation");
        return {};
    }
};

constexpr bus::PublisherOptions lazy_options{fixture_slots, message_bytes, bus::Allocation::Lazy};

// A management client may enumerate every idle source repeatedly. Only the
// panel's real subscriptions may reserve counters or active ring mappings.
void test_lazy_directory() {
    constexpr std::size_t registered = 4365;
    constexpr std::size_t visible = 14;
    constexpr std::size_t panel_cycles = 2;
    constexpr std::uint64_t writer = 1;
    constexpr std::uint64_t observer = writer + panel_cycles + 1;
    // The panel subscribes at the very end of the sorted directory. A filter
    // applied after scanning 128 unfiltered records would miss every match.
    constexpr std::size_t fixed_width_base = 10000;
    const auto name = [](std::size_t index) {
        return "control/" + std::to_string(fixed_width_base + registered - index);
    };
    auto journal = std::make_shared<PublisherJournal>();
    auto manager = take(detail::BusManager::create({}, journal));
    Connection source;
    Connection monitor;
    for (std::size_t index = 0; index < registered; ++index) {
        auto payload = advertise_payload(name(index), bus::Allocation::Lazy);
        (void)take(manager_request(*manager, source, writer, detail::Advertise, std::move(payload)));
    }
    ok(manager->drain_until(deadline()));
    check(journal->allocations == 0, "idle directory allocated shared resources");

    const auto inspect = [&](std::size_t active) {
        ok(manager->drain_until(deadline()));
        const auto allocations = journal->allocations;
        const auto reservations = journal->records;
        bus::TopicQuery selection;
        std::set<std::string> names;
        control::Clock::duration all_time{};
        std::size_t pages = 0;
        do {
            const auto start = control::Clock::now();
            auto page = take(manager->query_topics(selection, deadline()));
            all_time += control::Clock::now() - start;
            ++pages;
            for (const auto& row : page.topics) {
                check(row.publishers == 1 && names.insert(row.name).second, "central Lazy traversal");
            }
            selection.cursor = page.next;
        } while (!selection.cursor.empty());
        check(names.size() == registered, "incomplete Lazy directory");
        const auto last = take(manager->query_topics({name(0), 0, {}}, deadline(), detail::TopicMatch::Prefix));
        check(last.topics.size() == 1 && last.topics.front().name == name(0) && last.next.empty(),
              "prefix must seek to the end of the Lazy directory in one turn");
        const auto absent = take(manager->query_topics({"control/z", 0, {}}, deadline(), detail::TopicMatch::Prefix));
        check(absent.topics.empty() && absent.next.empty(), "missing range completes immediately");
        selection.visibility = bus::TopicVisibility::InUse;
        const auto start = control::Clock::now();
        const auto matches = take(manager->query_topics(selection, deadline()));
        const auto filtered_time = control::Clock::now() - start;
        check(matches.next.empty() && matches.topics.size() == active, "sparse catalog must fit one page");
        const auto summaries = take(client_request(*manager, monitor, observer, [&] {
            return monitor.client->query_topic_diagnostics(selection, deadline());
        }));
        check(summaries.next.empty() && summaries.topics.size() == active, "sparse summary must fit one page");
        bus::ConnectionCursor cursor;
        cursor.visibility = bus::TopicVisibility::InUse;
        const auto graph = take(client_request(*manager, monitor, observer, [&] {
            return monitor.client->list_topic_connections(cursor, deadline());
        }));
        check(graph.next.topic.empty() && graph.connections.size() == 2 * active,
              "sparse graph must fit one page");
        for (std::size_t index = 0; index < active; ++index) {
            const auto expected = name(active - 1 - index);
            check(matches.topics[index].name == expected && summaries.topics[index].name == expected &&
                  summaries.topics[index].publishers.size() == 1 && summaries.topics[index].subscribers == 1,
                  "sparse summary failed to match the catalog");
            const auto& publication = graph.connections[2 * index].key;
            const auto& subscription = graph.connections[2 * index + 1].key;
            check(publication.topic == expected && publication.role == bus::ConnectionRole::Publisher &&
                  subscription.topic == expected && subscription.role == bus::ConnectionRole::Subscriber,
                  "sparse graph lost a role");
        }
        std::cout << "central queries registered=" << registered << " active=" << active
                  << " all_pages=" << pages << " all_us="
                  << std::chrono::duration_cast<std::chrono::microseconds>(all_time).count()
                  << " in_use_pages=1 in_use_us="
                  << std::chrono::duration_cast<std::chrono::microseconds>(filtered_time).count() << '\n';
        for (std::size_t index = 0; index <= visible; ++index) {
            const auto topic = name(index);
            const bool expected = index < active;
            const auto page = take(manager->describe_topic(topic, {}, deadline()));
            const auto stats = take(manager->inspect_topic(topic, deadline()));
            check(page && stats && page->publishers.size() == 1 && stats->publishers.size() == 1 &&
                  page->subscribers.size() == (expected ? 1u : 0u) &&
                  stats->subscribers == page->subscribers.size(), "management lookup changed demand");
            const auto& entry = page->publishers.front();
            check(entry.allocation == bus::Allocation::Lazy &&
                  (entry.publisher.ring_epoch != 0) == expected &&
                  (entry.publisher.stats.shared_bytes != 0) == expected &&
                  stats->publishers.front().ring_epoch == entry.publisher.ring_epoch,
                  "wrong Lazy allocation state");
        }
        ok(manager->drain_until(deadline()));
        check(allocations == journal->allocations && reservations == journal->records,
              "read-only queries changed shared reservations");
    };

    inspect(0);
    for (std::size_t cycle = 0; cycle < panel_cycles; ++cycle) {
        const auto owner = writer + 1 + cycle;
        Connection panel;
        for (std::size_t index = 0; index < visible; ++index) {
            register_subscriber(*manager, panel, owner, name(index));
        }
        inspect(visible);
        manager->exited(owner);
        inspect(0);
        check(journal->records.empty(), "panel closed but Lazy storage remains");
    }
    manager->exited(writer);
    manager->exited(observer);
    ok(manager->drain_until(deadline()));
}

// Drive real sessions explicitly. Each receipt, release and mapping transition
// is observable without a timing assumption about the application pump.
struct LazyFixture {
    static constexpr std::uint64_t writer_mid = 1;
    static constexpr std::uint64_t reader_mid = 2;
    const std::string topic = "lazy/frames";
    Connection writer;
    Connection reader;
    std::shared_ptr<PublisherJournal> journal = std::make_shared<PublisherJournal>();
    std::atomic<std::uint64_t> budget{0};
    std::unique_ptr<detail::BusManager> manager;

    LazyFixture() {
        bus::Limits limits;
        limits.subscribers_per_topic = fixture_readers;
        manager = take(detail::BusManager::create(limits, journal, {}, {}, [this]() -> Result<std::uint64_t> {
            return budget.load();
        }));
    }

    auto advertise(bus::PublisherOptions options = lazy_options) {
        return take(client_request(*manager, writer, writer_mid, [&] {
            return writer.client->advertise<Frame>(topic, options);
        }));
    }

    auto subscribe(bus::SubscriberOptions options = {}) {
        return client_request(*manager, reader, reader_mid, [&] {
            return reader.client->subscribe<Frame>(topic, options);
        });
    }

    void sync_writer() {
        dispatch_page(*manager, writer, writer_mid, take(writer.module->receive_until(deadline())));
        ok(manager->drain_until(deadline()));
    }

    void unsubscribe(bus::Subscriber<Frame>& sub) {
        ok(client_request(*manager, reader, reader_mid, [&] { return sub.close(); }));
        ok(manager->drain_until(deadline()));
    }

    void check_visibility(bool subscribed, bool in_use) {
        bus::TopicQuery query;
        query.visibility = bus::TopicVisibility::Subscribed;
        const auto readers = take(manager->query_topics(query, deadline()));
        query.visibility = bus::TopicVisibility::InUse;
        const auto paired = take(manager->query_topics(query, deadline()));
        check(readers.topics.size() == (subscribed ? 1u : 0u), "stale subscription index");
        check(paired.topics.size() == (in_use ? 1u : 0u), "stale paired Topic index");
    }
};

void test_lazy_generations() {
    LazyFixture fixture;
    fixture.budget.store(1);
    auto publisher = fixture.advertise();
    auto sample = make_message<Frame>();
    const auto notifications = notification_calls.load();
    check(fixture.journal->records.empty() && publisher.stats().shared_bytes == 0, "idle storage");
    check(take(publisher.push(*sample)) == bus::PublishStatus::NoSubscribers, "idle outcome");
    auto empty = take(publisher.get_next());
    check(!empty.available() && !take(publisher.get_next()).available(), "idle loan consumed a slot");
    check(empty.skip_reason() == bus::PublishStatus::NoSubscribers, "idle loan lost its reason");
    check(notification_calls.load() == notifications, "idle notification");
    auto rejected = fixture.subscribe();
    check(!rejected && rejected.error().is(bus::ErrorCode::ResourceExhausted), "first activation needs budget");

    fixture.budget.store(0);
    auto first = take(fixture.subscribe());
    fixture.sync_writer();
    check(fixture.journal->records.size() == 3, "first ring and counter");
    failed_mapping.store(bus::ErrorOperation::MapCounter);
    auto failed = publisher.push(*sample);
    check(!failed && failed.error().is_operation(bus::ErrorOperation::MapCounter), "deferred map failure");
    ok(publisher.push(*sample));
    auto original = take(first.get_last());
    const auto old_core = detail::DispatchAccess::core(first);
    check(detail::needs_dispatch(old_core), "latest must not consume pending work");
    check(original->get_topic_count() == 1, "idle and failed publication changed count");
    auto active = take(publisher.get_next());
    auto moved = std::move(active);
    check(!active.available() && moved.available(), "move loan");
    auto invalid = publisher.commit(empty);
    check(!invalid && invalid.error().is(bus::ErrorCode::InvalidLoan) && moved.available(),
          "empty loan consumed a real reservation");

    fixture.unsubscribe(first);
    check(!detail::needs_dispatch(old_core), "closed subscription scheduled again");
    check(fixture.journal->records.empty(), "retired names remain active");
    // Delay the zero-count page. Even this stale Host cannot commit into a new generation.
    auto second = take(fixture.subscribe());
    fixture.sync_writer();
    fixture.sync_writer();
    check(moved.available(), "retirement revoked borrowed bytes");
    moved->data().sequence = 42;
    auto stale = publisher.commit(moved);
    check(!stale && stale.error().is(bus::ErrorCode::InvalidLoan) && !moved.available() && !moved.skip_reason(),
          "an expired loan is not a skipped loan");
    auto no_data = second.get_last();
    check(!no_data && no_data.error().is(bus::ErrorCode::NoPublishedData), "old sample was replayed");
    const auto new_core = detail::DispatchAccess::core(second);
    check(!detail::needs_dispatch(new_core), "old generation leaked into replacement");
    auto fresh = take(publisher.get_next());
    check(fresh.available(), "stale commit blocked the next generation");
    fresh->data().sequence = 73;
    ok(publisher.commit(fresh));
    check(detail::needs_dispatch(new_core) && !detail::needs_dispatch(old_core), "wrong generation selected");
    check(!fresh.available(), "committed loan still usable");
    auto value = take(second.get_last());
    check(value->get_topic_count() == 2 && value->data().sequence.get() == 73 &&
          value->publisher_instance() == original->publisher_instance(), "identity/count continuity");

    fixture.unsubscribe(second);
    check(take(publisher.push(*sample)) == bus::PublishStatus::NotReady, "stale demand is not ready");
    check(take(publisher.get_next()).skip_reason() == bus::PublishStatus::NotReady,
          "handoff must not report timeout or idle");
    fixture.sync_writer();
    check(take(publisher.push(*sample)) == bus::PublishStatus::NoSubscribers, "idle after catch-up");
    ok(client_request(*fixture.manager, fixture.writer, fixture.writer_mid, [&] { return publisher.close(); }));
    check(fixture.journal->records.empty(), "closed idle registration");
}

// A test thread stops at exactly one data-path boundary. A failed assertion
// must never strand the other thread or throw while a read lease is held.
struct DataPathPause {
    std::promise<void> entered;
    std::promise<void> resume;
    bool timed_out = false;

    void pause() {
        entered.set_value();
        timed_out = resume.get_future().wait_until(deadline()) != std::future_status::ready;
    }

    void wait_for_entry() {
        check(entered.get_future().wait_until(deadline()) == std::future_status::ready, "data path did not pause");
    }
};

void test_loan_close_admission(bool capture) {
    LazyFixture fixture;
    auto subscriber = take(client_request(*fixture.manager, fixture.reader, fixture.reader_mid, [&] {
        return fixture.reader.client->subscribe_loaned<Frame>("!camera/image");
    }));
    const auto core = detail::DispatchAccess::core(subscriber);
    DataPathPause gate;
    auto dispatch = std::async(std::launch::async, [&] {
        gate.wait_for_entry();
        // Make the close decision finish only after the pump finds the
        // operation lock held. Both paths must observe normal retirement.
        detail::testing::loan_admission_contended = [&] {
            gate.resume.set_value();
        };
        if (capture) {
            auto result = detail::capture(core);
            return !result && result.error().is(bus::ErrorCode::Closed);
        }

        auto result = detail::read_loan_batch(core, {}, Frame::schema());
        return !result && result.error().is(bus::ErrorCode::Closed);
    });
    ok(client_request(*fixture.manager, fixture.reader, fixture.reader_mid, [&] {
        detail::testing::before_loan_close = [&] {
            gate.pause();
        };
        return subscriber.close();
    }));
    check(dispatch.get() && !gate.timed_out, "concurrent dedicated close must not fail the pump");
}

enum class LoanRetirement { BeforeCallback, AfterCallback, Shutdown };

void test_loan_retirement(LoanRetirement window) {
    using Access = message::detail::FrameworkAccess;
    constexpr std::uint64_t subscription_id = 42;
    auto source = descriptor();
    source.publisher = "camera";
    source.readers = 1;
    auto ring = take(detail::RingBuffer::create(source));
    unsigned release_requests = 0;
    Connection connection;
    detail::ControlTransport transport;
    transport.send = [&](control::Frame frame) {
        if (frame.operation == detail::ReleaseBatch) {
            ++release_requests;
        }
        return connection.module->send(std::move(frame));
    };
    transport.close = [&] { connection.module->close(); };
    connection.client = take(detail::RuntimeAccess::create(std::move(transport)));
    auto pending = std::async(std::launch::async, [&] {
        return connection.client->subscribe_loaned<Frame>("!camera/image");
    });
    connection.reply(take(connection.central->receive_until(deadline())), subscription(subscription_id, &source));
    std::vector<bus::LoanedSubscriber<Frame>> handles;
    handles.push_back(take(pending.get()));
    const auto core = detail::DispatchAccess::core(handles.front());

    // Fill the ring so the next reservation has to reuse the borrowed slot.
    std::atomic<bool> closed{false};
    auto sample = make_message<Frame>();
    for (std::uint64_t sequence = 1; sequence <= source.slots; ++sequence) {
        sample->data().sequence = sequence;
        const auto image = take(sample->snapshot());
        const auto bytes = image.bytes();
        auto slot = take_reservation(ring->reserve(closed));
        check(bytes.size() <= slot.bytes.size(), "loan retirement fixture capacity");
        std::copy(bytes.begin(), bytes.end(), slot.bytes.begin());
        ok(ring->publish(slot, bytes.size(), sequence, sequence, sequence));
    }
    const auto batch = take(detail::capture(core));
    auto lease = take(detail::read_loan_batch(core, batch, Frame::schema()));
    const auto escaped = lease->access;
    const auto& token = ring->reader(lease->reader).token;
    const auto protected_token = detail::shared_load(token);
    check(protected_token != 0 && Access::readable(escaped), "no active reader to retire");

    // Context can discard a delivery before entry or keep it briefly after the
    // callback's facade goes out of scope. Only the delivery owns the pin.
    if (window != LoanRetirement::BeforeCallback) {
        const auto loan = detail::DispatchAccess::loan<Frame>(*lease);
        check(loan.data().sequence.get() == 1, "wrong borrowed sample");
    }
    unsigned retirements = 0;
    bool safe_retirement = false;
    struct ResetHook {
        ~ResetHook() {
            detail::testing::during_subscriber_retire = {};
        }
    } reset;
    // This hook runs inside noexcept cleanup. Check its observations afterwards.
    detail::testing::during_subscriber_retire = [&] {
        ++retirements;
        safe_retirement = !Access::readable(escaped) && detail::shared_load(token) == 0;
    };
    handles.clear();
    check(detail::closed(core) && !detail::needs_dispatch(core), "cleared loan was still schedulable");
    auto cancelled = detail::read_loan_batch(core, batch, Frame::schema());
    check(!cancelled && cancelled.error().is(bus::ErrorCode::Closed), "read admitted after clear");
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    check(retirements == 0 && release_requests == 0 && detail::inspect_sources(core).size() == 1,
          "unsubscribe preceded delivery cleanup");
    if (window == LoanRetirement::Shutdown) {
        detail::RuntimeAccess::shutdown(*connection.client);
    }
    check(Access::readable(escaped) && detail::shared_load(token) == protected_token,
          "teardown revoked an admitted reader");
    constexpr detail::ReaderWait no_wait{detail::ReaderWait::Mode::Timed, 0};
    check(!take(ring->reserve(closed, no_wait)), "writer reused a protected slot during teardown");

    lease.reset();
    check(retirements == 1 && safe_retirement && detail::inspect_sources(core).empty(),
          "retirement must follow view revocation and reader release exactly once");
    if (window != LoanRetirement::Shutdown) {
        connection.expect_release(detail::Unsubscribe, subscription_id);
    }
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    check(release_requests == (window == LoanRetirement::Shutdown ? 0u : 1u),
          "duplicate unsubscribe or send after shutdown");
    auto reusable = take_reservation(ring->reserve(closed, no_wait));
    ring->abandon(reusable);
}

void test_reader_timeout() {
    LazyFixture fixture;
    constexpr auto overflow = std::chrono::duration_cast<std::chrono::milliseconds>(
        (std::chrono::nanoseconds::max)()) + 1ms;
    for (const auto invalid : {-1ms, overflow}) {
        auto rejected = fixture.writer.client->advertise<Frame>(fixture.topic, {.reader_wait_timeout = invalid});
        check(!rejected && rejected.error().is(bus::ErrorCode::InvalidArgument) &&
                  rejected.error().is_operation(bus::ErrorOperation::Advertise), "invalid timeout reached central");
    }

    constexpr auto budget = 5ms;
    auto options = lazy_options;
    options.reader_wait_timeout = budget;
    auto publisher = fixture.advertise(options);
    auto first = take(fixture.subscribe());
    fixture.sync_writer();
    auto second = take(fixture.subscribe());
    fixture.sync_writer();

    // Pause inside the first reader's real copy, then park the writer after
    // its first collision. The second reader observes the tentative gate.
    auto sample = make_message<Frame>();
    sample->data().sequence = 1;
    ok(publisher.push(*sample));
    DataPathPause copying;
    auto reading = std::async(std::launch::async, [&] {
        detail::testing::during_reader_copy = [&] { copying.pause(); };
        auto result = first.get_last();
        detail::testing::during_reader_copy = {};
        return result;
    });
    copying.wait_for_entry();
    sample->data().sequence = 2;
    ok(publisher.push(*sample));
    DataPathPause collision;
    auto writing = std::async(std::launch::async, [&] {
        detail::testing::after_reader_collision = [&] { collision.pause(); };
        auto result = publisher.get_next();
        detail::testing::after_reader_collision = {};
        return result;
    });
    collision.wait_for_entry();
    const auto past_deadline = control::Clock::now() + budget;
    auto reentry = publisher.push(*sample);
    check(!reentry && reentry.error().is(bus::ErrorCode::OperationInProgress),
          "simultaneous handle use must not be misreported as a timeout");
    const auto core = detail::DispatchAccess::core(second);
    auto blocked = detail::read_image_batch(core, take(detail::capture(core)));
    check(!blocked && blocked.error().is(bus::ErrorCode::NoNewData) && second.stats().lost_messages == 0,
          "reader skipped past a tentatively closed slot");

    copying.resume.set_value();
    const auto original = take(reading.get());
    check(!copying.timed_out && original->data().sequence.get() == 1, "protected copy changed");
    // The reader is gone before the writer resumes, but expiry still wins.
    std::this_thread::sleep_until(past_deadline);
    collision.resume.set_value();
    auto loan = take(writing.get());
    check(!collision.timed_out && !loan.available() && loan.skip_reason() == bus::PublishStatus::ReaderTimeout,
          "descheduled writer took the slot after its deadline");

    check(detail::needs_dispatch(core), "restored publication needs no new wakeup");
    const auto boundary = take(detail::capture(core));
    const auto a = take(detail::read_image_batch(core, boundary));
    const auto b = take(detail::read_image_batch(core, boundary));
    check(a->topic_count == original->get_topic_count() && a->timestamp == original->get_message_timestamp() &&
              a->monotonic_timestamp == original->get_message_monotonic_timestamp() && b->topic_count == 2 &&
              take(Frame::from_bytes(a->image.bytes()))->data().sequence.get() == 1 &&
              take(Frame::from_bytes(b->image.bytes()))->data().sequence.get() == 2 &&
              !detail::needs_dispatch(core) && second.stats().lost_messages == 0 && second.stats().overwrite_events == 0,
          "timeout corrupted retained samples, ordering or gap accounting");
    const auto info = take(client_request(*fixture.manager, fixture.writer, fixture.writer_mid, [&] {
        return fixture.writer.client->inspect_topic(fixture.topic, deadline());
    }));
    check(info && info->publishers.size() == 1, "missing writer diagnostics");
    const auto& stats = info->publishers.front().stats;
    check(stats.collisions == 1 && stats.reader_timeouts == 1 && stats.current_wait_ns == 0 &&
              stats.published == 2 && stats.total_wait_ns == stats.longest_wait_ns,
          "timeout diagnostics did not survive the control channel");
    auto retry = take(publisher.get_next());
    check(retry.available() && !retry.skip_reason(), "timeout leaked a write loan");
    ok(publisher.commit(retry));
    check(take(second.get_last())->get_topic_count() == 3, "timeout advanced the shared counter");
}

void test_network_commit_race() {
    NetworkFixture fixture;
    auto& app = *fixture.app.client;
    const std::string topic = "@other/race";
    auto subscribe = [&] { return take(fixture.local([&] { return app.subscribe<Frame>(topic); })); };
    auto reader = subscribe();
    auto source = take(fixture.import_source(topic, fixture.demands().topics.front().id, "camera"));
    fixture.receive_attach();

    const auto snapshot = take(make_message<Frame>()->snapshot());
    const std::vector<std::byte> bytes(snapshot.bytes().begin(), snapshot.bytes().end());
    DataPathPause gate;
    auto pushing = std::async(std::launch::async, [&] {
        detail::testing::before_count_claim = [&] { gate.pause(); };
        auto result = source.try_push(bytes, 1);
        detail::testing::before_count_claim = {};
        return result;
    });
    gate.wait_for_entry();
    ok(fixture.local([&] { return reader.close(); }));
    auto replacement = subscribe();
    auto next = take(fixture.import_source(topic, fixture.demands().topics.front().id, "camera"));
    fixture.receive_attach();
    gate.resume.set_value();
    check(take(pushing.get()) == bus::PublishStatus::NoSubscribers && !gate.timed_out,
          "counter seal reported a false import failure");
    ok(next.try_push(bytes, 2));
    check(take(replacement.get_last())->get_topic_count() == 1, "counter leaked across demand generations");
    ok(fixture.network([&] { return source.close(); }));
    ok(fixture.network([&] { return next.close(); }));
    ok(fixture.local([&] { return replacement.close(); }));
}

void test_network_pages() {
    NetworkFixture fixture;
    auto& app = *fixture.app.client;
    std::vector<bus::Subscriber<Frame>> all;
    all.push_back(take(fixture.local([&] { return app.subscribe<Frame>("ordinary"); })));
    for (std::uint32_t i = 0; i <= detail::topics_per_page; ++i) {
        all.push_back(take(fixture.local([&] {
            return app.subscribe<Frame>("@other/stream-" + std::to_string(i));
        })));
    }
    const auto first = fixture.demands();
    check(first.topics.size() == detail::topics_per_page && first.next == first.topics.back().name,
          "remote demand continuation");
    const auto last = fixture.demands(first.next);
    check(last.topics.size() == 1 && last.topics.front().name > first.next && last.next.empty(),
          "extra local demand or missing continuation");

    // Simulate a confirmed service exit. Only the replacement generation
    // may read the retained set or re-establish the import on that demand.
    const auto& retained = last.topics.front();
    auto source = take(fixture.import_source(retained.name, retained.id, "old-service"));
    fixture.receive_attach();
    fixture.manager->exited(fixture.service_mid);
    ok(fixture.manager->drain_until(deadline()));
    fixture.receive_attach();
    Connection replacement;
    replacement.network_service = true;
    auto after_restart = take(client_request(*fixture.manager, replacement, fixture.service_mid + 1, [&] {
        return detail::ImageAccess::demands(*replacement.client, first.next, deadline());
    }));
    check(after_restart.topics.size() == 1 && after_restart.topics.front().id == retained.id,
          "service exit lost the still-live subscriber demand");
    for (auto& sub : all) {
        ok(fixture.local([&] { return sub.close(); }));
    }
}

void test_dispatch_readiness() {
    LazyFixture fixture;
    auto subscriber = take(fixture.subscribe());
    const auto core = detail::DispatchAccess::core(subscriber);
    check(detail::needs_dispatch(core), "first check must resolve the source list");

    // Force Attach between the snapshot and its completion. No second wake
    // should be necessary to discover that the empty snapshot is obsolete.
    DataPathPause gate;
    auto capture = std::async(std::launch::async, [&] {
        detail::testing::after_source_snapshot = [&] { gate.pause(); };
        return take(detail::capture(core));
    });
    gate.wait_for_entry();
    auto first = fixture.advertise();
    auto receive_change = [&] {
        dispatch_page(*fixture.manager, fixture.reader, fixture.reader_mid,
                      take(fixture.reader.module->receive_until(deadline())));
        ok(fixture.manager->drain_until(deadline()));
    };
    receive_change();
    gate.resume.set_value();
    check(capture.get().empty() && !gate.timed_out, "old snapshot was not isolated");
    check(detail::needs_dispatch(core), "lost Attach during refresh");

    auto boundary = take(detail::capture(core));
    check(boundary.size() == 1 && !detail::needs_dispatch(core), "idle mapped source");
    auto sample = make_message<Frame>();
    ok(first.push(*sample));
    check(detail::needs_dispatch(core), "publication without callback notifications");
    auto beyond = detail::read_image_batch(core, boundary);
    check(!beyond && beyond.error().is(bus::ErrorCode::NoNewData), "extended original batch");
    check(detail::needs_dispatch(core), "probe consumed the next batch");
    take(detail::read_image_batch(core, take(detail::capture(core))));
    check(!detail::needs_dispatch(core), "drained source kept scheduling");

    auto second = fixture.advertise({fixture_slots, message_bytes});
    receive_change();
    check(detail::needs_dispatch(core), "second attachment was invisible");
    check(take(detail::capture(core)).size() == 2 && !detail::needs_dispatch(core), "two mapped sources");
    ok(second.push(*sample));
    ok(first.push(*sample));
    boundary = take(detail::capture(core));
    take(detail::read_image_batch(core, boundary));
    check(detail::needs_dispatch(core), "one unread publisher must keep the topic ready");
    take(detail::read_image_batch(core, boundary));
    check(!detail::needs_dispatch(core), "both publishers drained");

    for (unsigned i = 0; i <= fixture_slots; ++i) {
        ok(second.push(*sample));
    }
    check(detail::needs_dispatch(core) && subscriber.stats().lost_messages == 0, "probe counted a gap");
    boundary = take(detail::capture(core));
    for (unsigned i = 0; i < fixture_slots; ++i) {
        take(detail::read_image_batch(core, boundary));
    }
    check(!detail::needs_dispatch(core) && subscriber.stats().lost_messages == 1, "gap not counted once");
    fixture.unsubscribe(subscriber);
    check(!detail::needs_dispatch(core), "retired subscription still eligible");
}

void test_idle_dispatch_failure() {
    LazyFixture fixture;
    auto subscriber = take(fixture.subscribe());
    const auto core = detail::DispatchAccess::core(subscriber);
    check(take(detail::capture(core)).empty() && !detail::needs_dispatch(core), "empty subscription");
    detail::RuntimeAccess::shutdown(*fixture.reader.client);
    check(detail::needs_dispatch(core), "empty subscription masked session failure");
    auto failed = detail::capture(core);
    check(!failed && failed.error().is(bus::ErrorCode::Closed), "lost session error");
}

// Exercise the same core reference the pump retains independently of the
// public handle. The owner may move the handle into close() while we pause.
Result<void> probe_subscriber(std::string_view path, const std::shared_ptr<detail::SubscriberCore>& core,
                              const detail::ReadBatch& boundary) {
    if (path == "capture") {
        auto batch = detail::capture(core);
        if (!batch) {
            return std::unexpected(batch.error());
        }

        check(batch->size() == 1 && batch->front().upper == 1, "missing source boundary");
        return {};
    }

    if (path == "image") {
        auto delivery = detail::read_image_batch(core, boundary);
        if (!delivery) {
            return std::unexpected(delivery.error());
        }

        check((*delivery)->topic_count == 1, "unexpected image");
        return {};
    }

    const auto factory = [](message::detail::Binding binding) -> std::unique_ptr<BaseMessage> {
        return std::unique_ptr<Frame>(new Frame(message::detail::RecordAccess::bind<Frame>(std::move(binding))));
    };
    check(path == "latest" || path == "read", "unknown subscriber path");
    auto delivery = path == "latest" ? detail::read(core, true, Frame::schema(), factory)
                                     : detail::read_batch(core, boundary, Frame::schema(), factory);
    if (!delivery) {
        return std::unexpected(delivery.error());
    }

    check((*delivery)->get_topic_count() == 1, "unexpected message");
    return {};
}

void test_subscriber_race(std::string_view path, std::string_view owner) {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto subscriber = take(fixture.subscribe());
    fixture.sync_writer();
    ok(publisher.push(*make_message<Frame>()));
    const auto core = detail::DispatchAccess::core(subscriber);
    detail::testing::subscriber_refreshed = false;
    const auto boundary = take(detail::capture(core));
    check(detail::testing::subscriber_refreshed, "initial capture skipped refresh");
    DataPathPause gate;
    bool refreshed = false;
    bool eligible = false;
    auto attempt = std::async(std::launch::async, [&] {
        detail::testing::before_subscriber_lock = [&] {
            gate.pause();
            eligible = detail::needs_dispatch(core);
        };
        detail::testing::subscriber_refreshed = false;
        auto result = probe_subscriber(path, core, boundary);
        refreshed = detail::testing::subscriber_refreshed;
        return result;
    });
    gate.wait_for_entry();

    // Do not assert from a noexcept close or a protected Reader copy. A
    // timeout releases the holder and fails the test after both sides exit.
    bool finished_in_window = false;
    auto resume_probe = [&] {
        gate.resume.set_value();
        finished_in_window = attempt.wait_until(deadline()) == std::future_status::ready;
    };
    const bool retiring = owner == "closing" || owner == "retired";
    if (owner == "closing") {
        ok(client_request(*fixture.manager, fixture.reader, fixture.reader_mid, [&] {
            detail::testing::during_subscriber_retire = resume_probe;
            return subscriber.close();
        }));
    } else if (owner == "retired") {
        fixture.unsubscribe(subscriber);
        resume_probe();
    } else {
        // Keep hooks local to a short-lived thread. Neither snapshot nor
        // get_last may advance the callback cursor.
        std::async(std::launch::async, [&] {
            if (owner == "stats") {
                detail::testing::during_subscriber_stats = resume_probe;
                check(subscriber.stats().lost_messages == 0, "unexpected loss");
                return;
            }

            check(owner == "reader", "unknown lock owner");
            detail::testing::during_reader_copy = resume_probe;
            check(take(subscriber.get_last())->get_topic_count() == 1, "active read failed");
        }).get();
    }

    auto result = attempt.get();
    check(finished_in_window && !gate.timed_out, "missed subscriber interleaving");
    check(detail::closed(core) == retiring, "unexpected core lifetime");
    check(eligible == !retiring, "readiness blocked or misclassified a concurrent operation");
    const auto operation = path == "latest" ? bus::ErrorOperation::GetLast : bus::ErrorOperation::Next;
    const auto expected = retiring ? bus::ErrorCode::Closed : bus::ErrorCode::OperationInProgress;
    const bool expect_delivery = owner == "stats";
    std::cout << "path=" << path << " owner=" << owner << " closed=" << detail::closed(core)
              << " expected=" << (expect_delivery ? "success" : error_to_string(Error{expected, operation}))
              << " actual=" << (result ? "success" : error_to_string(result.error()))
              << " refreshed=" << refreshed << std::endl;

    if (!retiring) {
        // A rejected read leaves the same sample available after contention.
        if (!result || path == "capture" || path == "latest") {
            ok(probe_subscriber("read", core, boundary));
        }
        auto drained = probe_subscriber("read", core, boundary);
        check(!drained && drained.error().is(bus::ErrorCode::NoNewData), "callback cursor advanced incorrectly");
        fixture.unsubscribe(subscriber);
    }
    ok(fixture.manager->drain_until(deadline()));
    check(fixture.journal->records.empty(), "last unsubscribe leaked a reservation");
    check(!retiring || !refreshed, "retired Subscriber entered refresh");
    if (expect_delivery) {
        ok(result);
        return;
    }

    check(!result && result.error().is(expected) && result.error().is_operation(operation),
          "wrong subscriber admission result");
}

// Fill past the two-slot boundary, then drain both survivors. Every round
// contributes exactly one gap and one lost message to the active source.
void deliver_with_gap(bus::Publisher<Frame>& publisher, const Frame& sample,
                      const std::shared_ptr<detail::SubscriberCore>& core) {
    for (unsigned i = 0; i <= fixture_slots; ++i) {
        ok(publisher.push(sample));
    }
    const auto batch = take(detail::capture(core));
    for (unsigned i = 0; i < fixture_slots; ++i) {
        take(detail::read_image_batch(core, batch));
    }
}

void test_subscriber_statistics() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto subscriber = take(fixture.subscribe());
    fixture.sync_writer();
    const auto core = detail::DispatchAccess::core(subscriber);
    auto sample = make_message<Frame>();
    const auto initial = take(detail::capture(core));
    check(initial.size() == 1, "missing initial source");
    const auto original_id = initial.front().publisher;
    constexpr unsigned rounds = 256;
    std::atomic<std::uint64_t> observed{0};
    bool coherent = true;
    std::jthread sampler([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            const auto snapshot = subscriber.stats();
            const auto total = snapshot.lost_messages;
            if (snapshot.sources.size() != 1 || snapshot.sources.front().publisher != original_id ||
                snapshot.sources.front().lost_messages != total || snapshot.sources.front().overwrite_events != total ||
                snapshot.overwrite_events != total || snapshot.oversized_messages != 0 || total < observed.load()) {
                coherent = false;
                return;
            }
            observed.store(total);
        }
    });

    // Require samples during the run as well as at completion. A failed
    // assertion stops and joins the sampler before destroying the handle.
    const auto until = deadline();
    for (unsigned round = 1; round <= rounds; ++round) {
        deliver_with_gap(publisher, *sample, core);
        if (round == 1 || round == rounds) {
            while (observed.load() < round && control::Clock::now() < until) {
                std::this_thread::yield();
            }
            if (observed.load() != round) {
                break;
            }
        }
    }
    sampler.request_stop();
    sampler.join();
    check(coherent, "inconsistent totals or nonmonotonic snapshot");
    check(observed.load() == rounds, "sampling or delivery stopped progressing");

    ok(client_request(*fixture.manager, fixture.writer, fixture.writer_mid, [&] { return publisher.close(); }));
    auto refresh_reader = [&] {
        dispatch_page(*fixture.manager, fixture.reader, fixture.reader_mid,
                      take(fixture.reader.module->receive_until(deadline())));
        check(detail::needs_dispatch(core), "source change did not invalidate idle state");
        return take(detail::capture(core));
    };
    check(refresh_reader().empty(), "retired source still attached");
    check(!detail::needs_dispatch(core), "empty topology kept scheduling");
    auto retired = subscriber.stats();
    check(retired.sources.empty() && retired.lost_messages == rounds && retired.overwrite_events == rounds,
          "source retirement discarded totals or retained history");

    auto replacement = fixture.advertise();
    auto attached = refresh_reader();
    check(attached.size() == 1 && attached.front().publisher != original_id, "source identity reused");
    deliver_with_gap(replacement, *sample, core);
    auto current = subscriber.stats();
    check(current.lost_messages == rounds + 1 && current.overwrite_events == rounds + 1 &&
          current.sources.size() == 1 && current.sources.front().publisher == attached.front().publisher &&
          current.sources.front().lost_messages == 1 && current.sources.front().overwrite_events == 1,
          "replacement source inherited retired losses");
    fixture.unsubscribe(subscriber);
    const auto final = detail::stats(core);
    check(final.sources.empty() && final.lost_messages == rounds + 1 && final.overwrite_events == rounds + 1,
          "unexpected snapshot after unsubscribe");
    check(fixture.journal->records.empty(), "snapshot retained shared resources");
}

void test_oversized_statistics() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    constexpr std::uint64_t below_frame_size = 1;
    auto subscriber = take(fixture.subscribe({.max_message_bytes = below_frame_size}));
    fixture.sync_writer();
    ok(publisher.push(*make_message<Frame>()));
    const auto core = detail::DispatchAccess::core(subscriber);
    auto latest = subscriber.get_last();
    check(!latest && latest.error().is(bus::ErrorCode::CapacityExceeded) &&
          subscriber.stats().oversized_messages == 0, "get_last consumed oversized data");
    check(detail::needs_dispatch(core), "oversized message lost before accounting");
    const auto batch = take(detail::capture(core));
    constexpr unsigned attempts = 2;
    for (unsigned i = 0; i < attempts; ++i) {
        auto skipped = detail::read_image_batch(core, batch);
        check(!skipped && skipped.error().is(bus::ErrorCode::NoNewData), "oversized delivery");
        const auto stats = subscriber.stats();
        check(stats.oversized_messages == 1 && stats.lost_messages == 0 && stats.overwrite_events == 0,
              "oversized skip was repeated or misclassified");
        check(!detail::needs_dispatch(core), "oversized skip kept scheduling");
    }
    fixture.unsubscribe(subscriber);
}

// Opt-in comparison only. CTest checks correctness, never a timing threshold.
void measure_subscriber_reads() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto subscriber = take(fixture.subscribe());
    fixture.sync_writer();
    const auto core = detail::DispatchAccess::core(subscriber);
    auto message = make_message<Frame>();
    ok(publisher.push(*message));
    take(detail::read_image_batch(core, take(detail::capture(core))));

    auto measure = [](const char* label, auto action) {
        constexpr int warmup = 1000;
        constexpr int iterations = 30000;
        for (int i = 0; i < warmup; ++i) {
            action();
        }

        const auto start = control::Clock::now();
        for (int i = 0; i < iterations; ++i) {
            action();
        }
        const auto elapsed = control::Clock::now() - start;
        const auto nanos = std::chrono::duration<double, std::nano>(elapsed).count();
        std::cout << label << " ns/iteration=" << nanos / iterations << '\n';
    };
    measure("idle-check", [&] { check(!detail::needs_dispatch(core), "unexpected work"); });
    measure("idle-batch", [&] {
        auto result = detail::read_image_batch(core, take(detail::capture(core)));
        check(!result && result.error().is(bus::ErrorCode::NoNewData), "idle read");
    });
    measure("capture", [&] { take(detail::capture(core)); });
    measure("latest", [&] { take(subscriber.get_last()); });
    measure("delivery", [&] {
        ok(publisher.push(*message));
        take(detail::read_image_batch(core, take(detail::capture(core))));
    });
    check(subscriber.stats().lost_messages == 0, "unexpected loss in steady delivery");
    measure("overwrite", [&] {
        for (unsigned i = 0; i <= fixture_slots; ++i) {
            ok(publisher.push(*message));
        }
        take(detail::read_image_batch(core, take(detail::capture(core))));
    });
    check(subscriber.stats().overwrite_events != 0, "overwrite measurement missed its gap");
    fixture.unsubscribe(subscriber);
}

void test_lazy_counter_race() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto reader = take(fixture.subscribe());
    fixture.sync_writer();
    auto loan = take(publisher.get_next());
    DataPathPause gate;
    auto committing = std::async(std::launch::async, [&] {
        detail::testing::before_count_claim = [&] { gate.pause(); };
        return publisher.commit(loan);
    });
    gate.wait_for_entry();
    fixture.unsubscribe(reader);
    auto replacement = take(fixture.subscribe());
    fixture.sync_writer();
    fixture.sync_writer();
    gate.resume.set_value();
    auto rejected = committing.get();
    check(!gate.timed_out && !rejected && rejected.error().is(bus::ErrorCode::InvalidLoan),
          "sealed counter accepted an old publication");
    auto next = take(publisher.get_next());
    ok(publisher.commit(next));
    check(take(replacement.get_last())->get_topic_count() == 1, "retired count leaked into reactivation");

    auto outstanding = take(publisher.get_next());
    ok(client_request(*fixture.manager, fixture.writer, fixture.writer_mid, [&] { return publisher.close(); }));
    check(!outstanding.available(), "publisher close did not invalidate its outstanding loan");
}

void test_lazy_copy_race() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto reader = take(fixture.subscribe());
    fixture.sync_writer();
    ok(publisher.push(*make_message<Frame>()));
    const auto core = detail::DispatchAccess::core(reader);
    DataPathPause gate;
    auto copying = std::async(std::launch::async, [&] {
        detail::testing::during_reader_copy = [&] { gate.pause(); };
        return reader.get_last();
    });
    gate.wait_for_entry();
    // Use a separate owning reference, as a dispatch in flight would. Do not
    // move the public handle while the reader is using it.
    auto sampling = std::async(std::launch::async, [&] { return detail::stats(core); });
    check(sampling.wait_until(deadline()) == std::future_status::ready, "sampling blocked on Reader copy");
    const auto stats = sampling.get();
    check(stats.sources.size() == 1 && stats.lost_messages == 0, "wrong snapshot during copy");
    auto closing = std::async(std::launch::async, [&] { return detail::close_confirmed(core); });
    const auto until = deadline();
    while (!detail::closed(core) && control::Clock::now() < until) {
        std::this_thread::yield();
    }
    check(detail::closed(core) && closing.wait_for(0s) != std::future_status::ready,
          "release overtook a protected copy");
    gate.resume.set_value();
    auto delivered = take(copying.get());
    check(!gate.timed_out && delivered->get_topic_count() == 1, "copy lost during close");
    auto release = take(fixture.reader.central->receive_until(deadline()));
    check(release.operation == detail::ReleaseBatch, "expected last reader release");
    ok(fixture.manager->submit(fixture.reader_mid, "rollback-owner", fixture.reader.central, std::move(release)));
    auto receipt = receive_response(*fixture.manager, fixture.reader, fixture.reader_mid);
    ok(detail::RuntimeAccess::receive(*fixture.reader.client, std::move(receipt)));
    ok(closing.get());
    ok(fixture.manager->drain_until(deadline()));
    check(fixture.journal->records.empty(), "last reader retired without reclaiming the ring");
}

void test_lazy_concurrent_demand() {
    Connection other;
    constexpr std::uint64_t other_mid = 3;
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    // Keep both requests in flight until the central worker has accepted them.
    auto first = std::async(std::launch::async, [&] {
        return fixture.reader.client->subscribe<Frame>(fixture.topic);
    });
    auto second = std::async(std::launch::async, [&] {
        return other.client->subscribe<Frame>(fixture.topic);
    });
    const auto submit = [&](Connection& connection, std::uint64_t owner) {
        auto request = take(connection.central->receive_until(deadline()));
        ok(fixture.manager->submit(owner, "rollback-owner", connection.central, std::move(request)));
    };
    submit(fixture.reader, fixture.reader_mid);
    submit(other, other_mid);
    const auto dispatch = [&](Connection& connection, std::uint64_t owner) {
        auto reply = receive_response(*fixture.manager, connection, owner);
        ok(detail::RuntimeAccess::receive(*connection.client, std::move(reply)));
    };
    dispatch(fixture.reader, fixture.reader_mid);
    dispatch(other, other_mid);
    auto one = take(first.get());
    auto two = take(second.get());
    while (publisher.subscriber_count() != 2) {
        fixture.sync_writer();
    }
    check(fixture.journal->allocations == 3, "concurrent requests allocated two rings");
    ok(publisher.push(*make_message<Frame>()));
    check(take(one.get_last())->get_topic_count() == 1 && take(two.get_last())->get_topic_count() == 1,
          "concurrent readers did not see the same generation");
    fixture.unsubscribe(one);
    check(fixture.journal->records.size() == 3, "first unsubscribe freed active storage");
    ok(client_request(*fixture.manager, other, other_mid, [&] { return two.close(); }));
    ok(fixture.manager->drain_until(deadline()));
    check(fixture.journal->records.empty(), "last unsubscribe retained storage");
}

void test_lazy_deferred_open() {
    LazyFixture fixture;
    auto publisher = fixture.advertise();
    auto sample = make_message<Frame>();
    constexpr auto cycles = 8;
    for (int cycle = 0; cycle < cycles; ++cycle) {
        auto reader = take(fixture.subscribe());
        fixture.sync_writer();
        fixture.unsubscribe(reader);
        // Retire before the writer has ever mapped this allocation.
        check(take(publisher.push(*sample)) == bus::PublishStatus::NotReady, "missing retired writer mapping");
        ok(detail::RuntimeAccess::progress_control(*fixture.writer.client));
        auto request = take(fixture.writer.central->receive_until(deadline()));
        check(request.operation == detail::CheckSource, "expected deferred writer check");
        ok(fixture.manager->submit(fixture.writer_mid, "rollback-owner", fixture.writer.central, std::move(request)));
        auto reply = receive_response(*fixture.manager, fixture.writer, fixture.writer_mid);
        ok(detail::RuntimeAccess::receive(*fixture.writer.client, std::move(reply)));
        check(!publisher.has_subscribers(), "late mapping confirmation resurrected a writer");
    }
    auto reader = take(fixture.subscribe());
    fixture.sync_writer();
    ok(publisher.push(*sample));
    check(take(reader.get_last())->get_topic_count() == 1, "skipped generations advanced the count");
}

void test_lazy_batch() {
    LazyFixture fixture;
    auto first = fixture.advertise();
    auto second = fixture.advertise();
    const auto ring = detail::RingBuffer::control_bytes(fixture_slots, fixture_readers) +
                      fixture_slots * detail::RingBuffer::slot_stride(message_bytes);
    const auto exact = 2 * ring + sizeof(detail::SharedWord);
    fixture.budget.store(exact - 1);
    auto denied = fixture.subscribe();
    check(!denied && fixture.journal->allocations == 0, "aggregate preflight must precede acquisition");

    fixture.budget.store(exact);
    constexpr auto second_payload = 5;
    fixture.journal->reject_reserve = second_payload;
    auto partial = fixture.subscribe();
    ok(fixture.manager->drain_until(deadline()));
    check(!partial && fixture.journal->records.empty() && !first.has_subscribers() &&
          !second.has_subscribers(), "partial activation rollback");
    fixture.check_visibility(false, false);
    auto sub = take(fixture.subscribe());
    fixture.check_visibility(true, true);
    while (!second.has_subscribers() || !first.has_subscribers()) {
        fixture.sync_writer();
    }
    auto sample = make_message<Frame>();
    ok(first.push(*sample));
    ok(second.push(*sample));
    check(take(sub.get_last())->get_topic_count() == 2, "retry did not share one counter");
    fixture.budget.store(1);
    auto extra = take(fixture.subscribe());
    while (first.subscriber_count() != 2 || second.subscriber_count() != 2) {
        fixture.sync_writer();
    }
    check(first.subscriber_count() == 2 && fixture.journal->records.size() == 5, "additional reader reallocated");
    fixture.manager->exited(fixture.reader_mid);
    ok(fixture.manager->drain_until(deadline()));
    check(fixture.journal->records.empty(), "confirmed exit retained active storage");
}

void test_lazy_mixed() {
    LazyFixture fixture;
    auto eager = fixture.advertise({fixture_slots, message_bytes});
    auto lazy = fixture.advertise();
    auto sample = make_message<Frame>();
    ok(eager.push(*sample));
    const auto original = fixture.journal->records;
    fixture.journal->reject_reserve = fixture.journal->allocations + 1;
    auto failed = fixture.subscribe();
    check(!failed && fixture.journal->records == original, "failed activation disturbed Eager");
    fixture.check_visibility(false, false);
    auto subscriber = take(fixture.subscribe());
    fixture.check_visibility(true, true);
    while (!lazy.has_subscribers() || !eager.has_subscribers()) {
        fixture.sync_writer();
    }
    check(take(subscriber.get_last())->get_topic_count() == 1, "lost Eager history");
    ok(lazy.push(*sample));
    fixture.unsubscribe(subscriber);
    fixture.check_visibility(false, false);
    check(fixture.journal->records == original, "last unsubscribe retired Eager");
    ok(eager.push(*sample));
    auto replacement = take(fixture.subscribe());
    check(take(replacement.get_last())->get_topic_count() == 3, "mixed counter continuity");
}

void test_lazy_subscriber_first() {
    LazyFixture fixture;
    auto subscriber = take(fixture.subscribe());
    fixture.check_visibility(true, false);
    auto publisher = fixture.advertise();
    fixture.check_visibility(true, true);
    dispatch_page(*fixture.manager, fixture.reader, fixture.reader_mid,
                  take(fixture.reader.module->receive_until(deadline())));
    auto loan = take(publisher.get_next());
    check(loan.available(), "subscriber-first lazy loan");
    ok(publisher.commit(loan));
    check(take(subscriber.get_last())->get_topic_count() == 1, "initial subscriber attachment");
    {
        auto dropped = take(publisher.get_next());
        check(dropped.available(), "real loan expected");
    }
    auto blocked = publisher.get_next();
    check(!blocked && blocked.error().is(bus::ErrorCode::OutstandingLoan), "dropped loan contract");
    fixture.manager->exited(fixture.writer_mid);
    ok(fixture.manager->drain_until(deadline()));
    check(fixture.journal->records.size() == 1, "confirmed Publisher exit retained ring");
    fixture.check_visibility(true, false);
}

void test_unavailable_access(const char* executable) {
    auto service = take(osal::ProcessService::create());
    osal::SpawnOptions options;
    options.executable = std::filesystem::absolute(executable);
    options.arguments = {"lazy-invalid-access"};
    auto child = take(service.spawn(options));
    auto exit = child.wait_until(deadline());
    if (!exit) {
        (void)child.terminate();
        (void)child.wait_until(deadline());
        throw std::runtime_error("contract child timeout");
    }

    check(exit->kind == osal::ExitKind::Code && exit->value == vinc::detail::contract_fallback_exit_status,
          "empty loan dereference must enter the contract handler");
}

void test_publisher_reservation(unsigned collide_on, bool reject_retire = false) {
    Connection connection;
    auto journal = std::make_shared<PublisherJournal>();
    auto manager = take(detail::BusManager::create({}, journal));
    constexpr std::uint64_t original_owner = 1;
    constexpr std::uint64_t new_owner = 2;
    const std::string topic = "reservation/existing";
    (void)register_publisher(*manager, connection, original_owner, topic);
    ok(manager->drain_until(deadline()));
    const auto baseline = journal->records;
    journal->allocations = 0;
    journal->collide_on = collide_on;
    journal->reject_retire = reject_retire;
    journal->occupied_name = detail::shared_name('x');
    auto foreign = take(detail::NamedCounter::create(journal->occupied_name));
    check(take(foreign->next()) == 1, "initialize independent mapping");

    Connection other;
    auto result = manager_request(*manager, other, new_owner, detail::Advertise, advertise_payload(topic));
    ok(manager->drain_until(deadline()));
    if (collide_on == 0) {
        (void)take(std::move(result));
        manager->exited(new_owner);
        ok(manager->drain_until(deadline()));
    } else {
        const auto expected = collide_on == 1 ? bus::ErrorOperation::CreateControl : bus::ErrorOperation::CreatePayload;
        check(!result && result.error().is_operation(expected), "failure at wrong ring creation step");
        const auto causes = result.error().causes();
        check(!causes.empty() && causes.back().domain == ErrorDomain::Osal &&
              causes.back().code == static_cast<int>(osal::ErrorCode::AlreadyExists), "missing native name collision");
        auto reopened = take(detail::NamedCounter::open(journal->occupied_name));
        check(take(reopened->next()) == 2, "failure damaged the foreign mapping");
        std::cerr << error_to_string(result.error()) << " baseline=" << baseline.size()
                  << " current=" << journal->records.size() << '\n';
    }
    auto diagnostic = manager->last_registration_cleanup_failure();
    if (reject_retire) {
        check(diagnostic && diagnostic->primary == result.error() && diagnostic->control && diagnostic->payload,
              "lost independent Publisher rollback diagnostics");
        auto retained = baseline;
        retained.insert(diagnostic->control->resource_name);
        retained.insert(diagnostic->payload->resource_name);
        check(journal->records == retained && journal->retired.size() == 2 &&
              diagnostic->payload->resource_name == journal->occupied_name &&
              diagnostic->control->cleanup == journal->journal_error && diagnostic->payload->cleanup == journal->journal_error,
              "journal failures must preserve exactly both names");
        journal->reject_retire = false;
    } else {
        check(!diagnostic && journal->records == baseline, "Publisher left its shared memory names reserved");
    }
}

// Exercise the logical counter independently of any Publisher. Eager Topics
// keep their mapping for their entire lifetime, including subscriber-only gaps.
void test_subscriber_keeps_counter() {
    Connection reader;
    Connection writer;
    auto journal = std::make_shared<PublisherJournal>();
    auto manager = take(detail::BusManager::create(bus::Limits{}, journal));
    constexpr std::uint64_t reader_owner = 1;
    constexpr std::uint64_t writer_owner = 2;
    const std::string topic = "counter/continuity";
    auto subscriber = take(client_request(*manager, reader, reader_owner, [&] {
        return reader.client->subscribe<Frame>(topic);
    }));
    ok(manager->drain_until(deadline()));
    const auto retained = journal->records;
    check(retained.size() == 1, "subscriber-only topic must retain exactly one counter");

    // Apply each Attach and Detach through the real receiving Host, including its ACK.
    const auto synchronize_reader = [&] {
        dispatch_page(*manager, reader, reader_owner, take(reader.module->receive_until(deadline())));
        ok(manager->drain_until(deadline()));
    };

    auto sample = make_message<Frame>();
    for (const auto expected : {1u, 2u}) {
        auto publisher = take(client_request(*manager, writer, writer_owner, [&] {
            return writer.client->advertise<Frame>(topic, {fixture_slots, message_bytes});
        }));
        synchronize_reader();
        ok(publisher.push(*sample));
        check(take(subscriber.get_last())->get_topic_count() == expected, "replacement reset the topic count");
        ok(client_request(*manager, writer, writer_owner, [&] { return publisher.close(); }));
        synchronize_reader();
        check(journal->records == retained, "last Publisher close changed the subscriber-only counter");
    }

    ok(client_request(*manager, reader, reader_owner, [&] { return subscriber.close(); }));
    ok(manager->drain_until(deadline()));
    check(journal->records.empty(), "last Subscriber close retained an unused counter");
    manager->exited(reader_owner);
    manager->exited(writer_owner);
    ok(manager->drain_until(deadline()));
}

void test_counter_reactivation() {
    auto journal = std::make_shared<PublisherJournal>();
    detail::TopicCounter counter;
    std::optional<detail::NameCleanupFailure> cleanup;
    ok(counter.activate(journal, cleanup));
    const std::string original(counter.name());
    {
        auto first = take(detail::NamedCounter::open(original));
        auto second = take(detail::NamedCounter::open(original));
        check(take(first->next()) == 1, "first publication");
        ok(counter.activate(journal, cleanup));
        check(counter.name() == original && take(second->next()) == 2, "active counter was replaced");
    }

    ok(counter.seal_and_release());
    check(counter.name().empty() && journal->records.empty(), "counter backing was not released");
    auto gone = osal::SharedMemory::open(original, osal::SharedMemoryAccess::ReadOnly);
    check(!gone && gone.error().is(osal::ErrorCode::NotFound), "counter name survived retirement");

    failed_mapping.store(bus::ErrorOperation::MapCounter);
    auto failed = counter.activate(journal, cleanup);
    check(!failed && failed.error().is_operation(bus::ErrorOperation::MapCounter), "counter reactivation fault");
    check(counter.name().empty() && !cleanup && journal->records.empty(), "failed activation retained resources");
    ok(counter.activate(journal, cleanup));
    check(counter.name() != original, "retired name was reused");
    {
        auto resumed = take(detail::NamedCounter::open(std::string(counter.name())));
        check(take(resumed->next()) == 3, "counter restarted after a failed activation");
    }
    ok(counter.seal_and_release());
    check(journal->records.empty(), "resumed counter leaked its reservation");
}

// Create failures use an existing foreign name. Mapping failures happen after
// native creation. Both paths must restore the same admission and journal state.
void test_storage_failure(bus::ErrorOperation operation, unsigned collide_on = 0) {
    Connection connection;
    Connection retry;
    auto journal = std::make_shared<PublisherJournal>();
    bus::Limits limits;
    limits.subscribers_per_topic = fixture_readers;
    const auto one_topic = detail::RingBuffer::control_bytes(fixture_slots, fixture_readers) +
        fixture_slots * detail::RingBuffer::slot_stride(message_bytes) + sizeof(detail::SharedWord);
    limits.max_shared_bytes = 2 * one_topic;
    auto manager = take(detail::BusManager::create(limits, journal));
    constexpr std::uint64_t owner = 1;
    constexpr std::uint64_t retry_owner = 2;
    auto publisher = take(client_request(*manager, connection, owner, [&] {
        return connection.client->advertise<Frame>("mapping/original", {fixture_slots, message_bytes});
    }));
    auto subscriber = take(client_request(*manager, connection, owner, [&] {
        return connection.client->subscribe<Frame>("mapping/original");
    }));
    auto sample = make_message<Frame>();
    ok(publisher.push(*sample));
    check(take(subscriber.get_last())->get_topic_count() == 1, "missing first sample");
    ok(manager->drain_until(deadline()));
    const auto baseline = journal->records;

    std::shared_ptr<detail::NamedCounter> foreign;
    auto expected = osal::ErrorCode::ResourceExhausted;
    if (collide_on) {
        journal->occupied_name = detail::shared_name('x');
        foreign = take(detail::NamedCounter::create(journal->occupied_name));
        journal->collide_on = journal->allocations + collide_on;
        expected = osal::ErrorCode::AlreadyExists;
    } else {
        failed_mapping.store(operation);
    }

    auto rejected = manager_request(*manager, retry, retry_owner, detail::Advertise,
        advertise_payload("mapping/retry"));
    ok(manager->drain_until(deadline()));
    check(failed_mapping.load() == bus::ErrorOperation{}, "mapping fault did not reach the chosen step");
    check(!rejected && rejected.error().is(bus::ErrorCode::Io) && rejected.error().is_operation(operation),
        "storage failure lost its Bus operation");
    const auto causes = rejected.error().causes();
    check(!causes.empty() && causes.back().domain == ErrorDomain::Osal &&
        causes.back().code == static_cast<std::int32_t>(expected), "storage failure lost its OSAL cause");
    check(journal->records == baseline && !manager->last_registration_cleanup_failure(),
        "storage failure left owned resources or reservations");
    for (const auto& name : journal->retired) {
        if (name == journal->occupied_name) {
            auto intact = take(detail::NamedCounter::open(name));
            check(take(intact->next()) == 1, "collision damaged the foreign counter");
            continue;
        }

        auto absent = osal::SharedMemory::open(name, osal::SharedMemoryAccess::ReadOnly);
        check(!absent && absent.error().is(osal::ErrorCode::NotFound), "failed registration left a native object");
    }

    // A real loan and the retained sample both survive the unrelated failure.
    check(take(subscriber.get_last())->get_topic_count() == 1, "rollback evicted retained history");
    auto loan = take(publisher.get_next());
    ok(publisher.commit(loan));
    check(take(subscriber.get_last())->get_topic_count() == 2, "rollback broke existing traffic");
    (void)register_publisher(*manager, retry, retry_owner, "mapping/retry");
    manager->exited(retry_owner);
    ok(manager->drain_until(deadline()));
    check(journal->records == baseline, "retry did not release exactly its own resources");

    ok(client_request(*manager, connection, owner, [&] { return subscriber.close(); }));
    ok(client_request(*manager, connection, owner, [&] { return publisher.close(); }));
    ok(manager->drain_until(deadline()));
    check(journal->records.empty(), "close left a live registration");
    manager->exited(owner);
    ok(manager->drain_until(deadline()));
}

// Hold an authentic Detach in the application queue while the ring has no
// remaining handles. This isolates the lazy-open race from queue overflow.
template<bool Images = false>
void test_retired_source_before_dispatch(bool with_other_publisher) {
    Connection writer;
    Connection reader;
    Connection live_writer;
    auto manager = take(detail::BusManager::create());
    constexpr std::uint64_t writer_owner = 1;
    constexpr std::uint64_t reader_owner = 2;
    const std::string topic = "retirement/lazy-open";
    register_publisher(*manager, writer, writer_owner, topic);
    std::optional<bus::Publisher<Frame>> live;
    if (with_other_publisher) {
        live.emplace(take(client_request(*manager, live_writer, 3, [&] {
            return live_writer.client->advertise<Frame>(topic, {.slots = fixture_slots, .max_message_bytes = message_bytes});
        })));
        auto value = make_message<Frame>();
        value->data().sequence = 42;
        ok(live->push(*value));
    }
    auto subscribed = take(client_request(*manager, reader, reader_owner, [&] {
        if constexpr (Images) {
            return detail::ImageAccess::subscribe(*reader.client, topic, Frame::schema().hash);
        } else {
            return reader.client->subscribe<Frame>(topic);
        }
    }));
    manager->exited(writer_owner);
    ok(manager->drain_until(deadline()));
    auto detach = take(reader.module->receive_until(deadline()));
    // No control dispatcher is running. Waiting for central here would time out.
    auto core = detail::DispatchAccess::core(subscribed);
    auto captured = take(detail::capture(core));
    check(captured.size() == (live ? 1u : 0u), "pump includes only usable sources before Detach");
    const auto last = subscribed.get_last();
    if (live) {
        check(bool(last), "retirement must not hide another Publisher");
        if constexpr (Images) {
            check(take(Frame::from_bytes((*last)->image.bytes()))->data().sequence.get() == 42,
                  "retirement changed another Publisher image");
        } else {
            check((*last)->data().sequence == 42, "retirement changed another Publisher message");
        }
        check(captured.front().upper == 1, "live publication is dispatchable in this pump");
        if constexpr (Images) {
            auto delivered = take(detail::read_image_batch(core, captured));
            check(take(Frame::from_bytes(delivered->image.bytes()))->data().sequence.get() == 42,
                  "image pump delivers live data before confirmation");
            auto exhausted = detail::read_image_batch(core, captured);
            check(!exhausted && exhausted.error().is(bus::ErrorCode::NoNewData), "image pump finishes its batch");
        } else {
            const auto factory = [](message::detail::Binding binding) -> std::unique_ptr<BaseMessage> {
                return std::unique_ptr<Frame>(new Frame(message::detail::RecordAccess::bind<Frame>(std::move(binding))));
            };
            auto delivered = take(detail::read_batch(core, captured, Frame::schema(), factory));
            check(static_cast<Frame&>(*delivered).data().sequence == 42, "pump delivers live data before confirmation");
            auto exhausted = detail::read_batch(core, captured, Frame::schema(), factory);
            check(!exhausted && exhausted.error().is(bus::ErrorCode::NoNewData), "pump finishes its batch");
        }
    } else {
        check(!last && last.error().is(bus::ErrorCode::NoPublishedData), "no visible publication before Detach");
    }
    ok(detail::RuntimeAccess::progress_control(*reader.client));
    auto check_request = take(reader.central->receive_until(deadline()));
    check(check_request.operation == detail::CheckSource, "Host must check a missing mapping asynchronously");
    ok(manager->submit(reader_owner, "rollback-owner", reader.central, std::move(check_request)));
    auto confirmation = take(reader.module->receive_until(deadline()));
    if (live) {
        ok(detail::RuntimeAccess::receive(*reader.client, std::move(detach)));
        ok(detail::RuntimeAccess::receive(*reader.client, std::move(confirmation)));
    } else {
        ok(detail::RuntimeAccess::receive(*reader.client, std::move(confirmation)));
        check(detail::RuntimeAccess::inspect_attachments(*reader.client).empty(), "central confirmation removes stale source");
        ok(detail::RuntimeAccess::receive(*reader.client, std::move(detach)));
    }
    const auto after = subscribed.get_last();
    check(live ? bool(after) : (!after && after.error().is(bus::ErrorCode::NoPublishedData)), "retirement after dispatch");
}

template<bool Images = false>
void test_confirmed_missing_source(bool repair_mapping) {
    Connection connection;
    const auto source = descriptor();
    auto pending = std::async(std::launch::async, [&] {
        if constexpr (Images) {
            return detail::ImageAccess::subscribe(*connection.client, "missing/confirmed", Frame::schema().hash);
        } else {
            return connection.client->subscribe<Frame>("missing/confirmed");
        }
    });
    constexpr std::uint64_t subscription_id = 77;
    connection.reply(take(connection.central->receive_until(deadline())), subscription(subscription_id, &source));
    auto sub = take(pending.get());
    const auto first = sub.get_last();
    check(!first && first.error().is(bus::ErrorCode::NoPublishedData), "first missing mapping is pending");
    const auto core = detail::DispatchAccess::core(sub);
    check(!detail::needs_dispatch(core), "pending mapping polled before confirmation");
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto request = take(connection.central->receive_until(deadline()));
    control::Reader fields(request.payload);
    check(request.operation == detail::CheckSource && fields.string() == "missing/confirmed" &&
          fields.u64() == subscription_id && fields.u64() == source.id && fields.done(), "verify the exact relationship");
    ok(detail::RuntimeAccess::progress_control(*connection.client));
    auto capture = take(detail::capture(detail::DispatchAccess::core(sub)));
    check(capture.empty(), "pump must finish while confirmation is withheld");
    std::shared_ptr<detail::RingBuffer> repaired;
    if (repair_mapping) {
        repaired = take(detail::RingBuffer::create(source));
        check(take(detail::capture(detail::DispatchAccess::core(sub))).empty(),
              "repeated pump calls must not retry the native open before confirmation");
    }
    control::Bytes body;
    control::put_u32(body, 1);
    connection.reply(request, std::move(body));
    check(detail::needs_dispatch(core), "missing source confirmation was not observed");
    auto retry = detail::capture(detail::DispatchAccess::core(sub));
    if (repair_mapping) {
        check(retry && retry->size() == 1 && retry->front().publisher == source.id, "confirmed mapping can recover");
        check(!detail::needs_dispatch(core), "repaired empty mapping kept scheduling");
    } else {
        check(detail::needs_dispatch(core), "failed mapping must remain retryable");
        check(!retry && retry.error().is_operation(bus::ErrorOperation::OpenControl) && !retry.error().causes().empty()
              && retry.error().causes().back().domain == ErrorDomain::Osal
              && retry.error().causes().back().code == static_cast<std::int32_t>(osal::ErrorCode::NotFound),
              "confirmed missing source retains its native error");
    }
}

void test_second_ring_reserve(bool inject_exception) {
    auto journal = std::make_shared<PublisherJournal>();
    journal->reject_reserve = 2;
    journal->throw_on_reserve = inject_exception;
    detail::RegistrationCleanupFailure cleanup;
    bool threw = false;
    try {
        auto result = detail::RingBuffer::create(descriptor(), journal, cleanup);
        check(!result && result.error().is_operation(bus::ErrorOperation::Advertise) && !result.error().causes().empty() &&
              result.error().causes().back() == journal->journal_error.record(), "lost second reserve failure");
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    check(threw == inject_exception && journal->allocations == 2 && journal->records.empty() &&
          journal->retired.size() == 1 && !cleanup.control && !cleanup.payload, "first reserve rollback");
}

#ifdef __linux__
// Select control (first call) or payload (second). When cleanup is denied,
// verify the actual POSIX name survives for recovery and clean up the fixture.
void test_native_ring_rollback(bool fail_map, unsigned allocation, bool deny_unlink) {
    auto journal = std::make_shared<PublisherJournal>();
    journal->collide_on = allocation;
    journal->occupied_name = detail::shared_name('f');
    if (fail_map) {
        ring_maps_before_failure = allocation;
    } else {
        ring_sizes_before_failure = allocation;
    }
    if (deny_unlink) {
        ring_unlink_denied = journal->occupied_name;
    }
    detail::RegistrationCleanupFailure cleanup;
    auto result = detail::RingBuffer::create(descriptor(), journal, cleanup);
    ring_unlink_denied = {};
    const auto expected_map = allocation == 1 ? bus::ErrorOperation::MapControl : bus::ErrorOperation::MapPayload;
    const auto expected_create = allocation == 1 ? bus::ErrorOperation::CreateControl : bus::ErrorOperation::CreatePayload;
    check(!result && result.error().is_operation(fail_map ? expected_map : expected_create) && !result.error().causes().empty() &&
          result.error().causes().back().native.value() == (fail_map ? ENOMEM : ENOSPC), "lost primary ring failure");
    auto reopened = osal::SharedMemory::open(journal->occupied_name, osal::SharedMemoryAccess::ReadOnly);
    if (deny_unlink) {
        const auto& failure = allocation == 1 ? cleanup.control : cleanup.payload;
        const auto& other = allocation == 1 ? cleanup.payload : cleanup.control;
        check(reopened && failure && !other && failure->resource_name == journal->occupied_name &&
              failure->cleanup.native.value() == EACCES && journal->records == std::set{journal->occupied_name} &&
              journal->retired.size() == 1, "uncertain cleanup must retain only its own name");
        ok(osal::SharedMemory::unlink_name(journal->occupied_name));
    } else {
        check(!reopened && reopened.error().is(osal::ErrorCode::NotFound) && journal->records.empty() &&
              journal->retired.size() == 2 && !cleanup.control && !cleanup.payload, "confirmed ring rollback");
    }
    for (const auto& name : journal->retired) {
        auto retired = osal::SharedMemory::open(name, osal::SharedMemoryAccess::ReadOnly);
        check(!retired && retired.error().is(osal::ErrorCode::NotFound), "journal retired a surviving native name");
    }
}
#endif

void test_batch_ownership() {
    Connection owner;
    Connection other;
    auto manager = take(detail::BusManager::create());
    const auto publication = register_publisher(*manager, owner, 1, "batch/first");
    const auto foreign = register_publisher(*manager, other, 2, "batch/other");
    auto release = [&](std::initializer_list<std::uint64_t> ids) {
        control::Bytes body;
        control::put_u32(body, static_cast<std::uint32_t>(ids.size()));
        for (const auto id : ids) {
            control::put_u32(body, detail::ClosePublisher);
            control::put_u64(body, id);
        }

        return manager_request(*manager, owner, 1, detail::ReleaseBatch, std::move(body));
    };
    auto duplicate = release({publication.id, publication.id});
    check(!duplicate && duplicate.error().is(bus::ErrorCode::Protocol), "reject duplicate release");
    auto crossed = release({publication.id, foreign.id});
    check(!crossed && crossed.error().is(bus::ErrorCode::Protocol), "reject foreign release");
    // Both rejected batches began with a valid ID; it must still be owned and releasable.
    (void)take(release({publication.id}));
    auto ring = take(detail::RingBuffer::open(foreign, false));
    check(ring->alive(), "other owner retains live ring");
    manager->exited(2);
    ok(manager->drain_until(deadline()));
}

void test_registration_capacity_reuse() {
    Connection publisher_connection;
    Connection subscriber_connection;
    constexpr std::uint64_t publisher_owner = 1;
    constexpr std::uint64_t subscriber_owner = 2;
    constexpr std::uint32_t one_reader = 1;
    bus::Limits limits;
    limits.max_topics = 1;
    limits.publishers_per_topic = 1;
    limits.subscribers_per_topic = one_reader;
    limits.max_shared_bytes = detail::RingBuffer::control_bytes(fixture_slots, one_reader) +
                              fixture_slots * message_bytes + sizeof(detail::SharedWord);
    auto manager = take(detail::BusManager::create(limits));
    auto advertise = [&] {
        return publisher_connection.client->advertise<Frame>("single-topic", {fixture_slots, message_bytes});
    };
    auto failed_publisher = client_request(*manager, publisher_connection, publisher_owner,
                                           advertise, FaultPoint::CounterOpen);
    check(!failed_publisher && failed_publisher.error().is(bus::ErrorCode::ResourceExhausted) && fault_hit.load(),
          "failure after mapping must roll back publisher");
    process_release(*manager, publisher_connection, publisher_owner, detail::ClosePublisher);
    auto publisher = take(client_request(*manager, publisher_connection, publisher_owner, advertise));

    auto subscribe = [&] {
        return subscriber_connection.client->subscribe<Frame>("single-topic");
    };
    auto failed_subscriber = client_request(*manager, subscriber_connection, subscriber_owner,
                                            subscribe, FaultPoint::AttachmentDecode);
    check(!failed_subscriber && failed_subscriber.error().is(bus::ErrorCode::ResourceExhausted) && fault_hit.load(),
          "failure after topology installation must roll back subscriber");
    process_release(*manager, subscriber_connection, subscriber_owner, detail::Unsubscribe);
    auto subscriber = take(client_request(*manager, subscriber_connection, subscriber_owner, subscribe));
    auto close_subscriber = std::async(std::launch::async, [&] { return subscriber.close(); });
    process_release(*manager, subscriber_connection, subscriber_owner, detail::Unsubscribe);
    ok(close_subscriber.get());
    auto close_publisher = std::async(std::launch::async, [&] { return publisher.close(); });
    process_release(*manager, publisher_connection, publisher_owner, detail::ClosePublisher);
    ok(close_publisher.get());
    manager->exited(publisher_owner);
    manager->exited(subscriber_owner);
    ok(manager->drain_until(deadline()));
}

void test_readonly_timeout() {
    Connection connection;
    constexpr auto query_budget = std::chrono::milliseconds{50};
    auto call = std::async(std::launch::async, [&] {
        return connection.client->list_topic_connections({}, control::Clock::now() + query_budget);
    });
    auto request = take(connection.central->receive_until(deadline()));
    auto expired = call.get();
    check(!expired, "read-only query times out");
    check(connection.module->state() == control::State::Open, "query timeout retains control session");
    connection.reply(request, take(detail::encode_connections({})));
    auto retry = std::async(std::launch::async, [&] {
        return connection.client->list_topic_connections({}, deadline());
    });
    auto next = take(connection.central->receive_until(deadline()));
    connection.reply(next, take(detail::encode_connections({})));
    check(take(retry.get()).connections.empty(), "late reply retired; subsequent query succeeds");
    constexpr auto retirement_budget = std::chrono::milliseconds{30};
    for (std::size_t index = 0; index <= config::message_bus_pending_requests; ++index) {
        auto dropped = connection.client->list_topic_connections({}, control::Clock::now() + retirement_budget);
        check(!dropped, "lost reply times out");
        take(connection.central->receive_until(deadline()));
    }
    auto recovered = std::async(std::launch::async, [&] {
        return connection.client->list_topic_connections({}, deadline());
    });
    auto recovered_frame = take(connection.central->receive_until(deadline()));
    connection.reply(recovered_frame, take(detail::encode_connections({})));
    check(take(recovered.get()).connections.empty(), "lost replies never exhaust pending capacity");
}

void test_exit_cleanup(FaultPoint point) {
    Connection owner;
    Connection failed_observer;
    Connection healthy_observer;
    Connection writer;
    constexpr std::uint64_t owner_id = 1;
    constexpr std::uint64_t failed_observer_id = 2;
    constexpr std::uint64_t healthy_observer_id = 3;
    constexpr std::uint64_t writer_id = 4;
    bus::Limits limits;
    limits.max_topics = 2;
    limits.publishers_per_topic = 1;
    limits.subscribers_per_topic = fixture_readers;
    const auto ring_bytes = detail::RingBuffer::control_bytes(fixture_slots, fixture_readers) +
                            fixture_slots * message_bytes;
    limits.max_shared_bytes = 2 * (ring_bytes + sizeof(detail::SharedWord));
    auto manager = take(detail::BusManager::create(limits));
    const auto first = register_publisher(*manager, owner, owner_id, "a-first");
    auto retired_ring = take(detail::RingBuffer::open(first, false));
    (void)register_subscriber(*manager, failed_observer, failed_observer_id, "a-first");
    (void)register_subscriber(*manager, healthy_observer, healthy_observer_id, "a-first");
    const auto second = register_publisher(*manager, writer, writer_id, "z-last");
    const auto reader = register_subscriber(*manager, owner, owner_id, "z-last");
    auto ring = take(detail::RingBuffer::open(second, true));
    std::atomic<bool> closed{false};
    const auto reservation = take_reservation(ring->reserve(closed));
    ok(ring->publish(reservation, detail::minimum_message_bytes, 1, 1, 1));
    auto candidate = ring->candidate(0, false);
    check(candidate && ring->protect(*candidate, reader.reader), "fixture pins reader token");
    const auto next = take_reservation(ring->reserve(closed));
    ok(ring->publish(next, detail::minimum_message_bytes, 2, 2, 2));

    // The fixture performs no further work as owner_id. Its pinned token models
    // a process that died at the copy boundary; no concurrent reader exists here.
    arm(point);
    if (point == FaultPoint::None) {
        // Exercise a Result failure from send(), separately from thrown allocation failure.
        failed_observer.central->close();
    }

    manager->exited(owner_id);
    ok(manager->drain_until(deadline()));
    check(point == FaultPoint::None || fault_hit.load(), "Detach failure was injected");
    check(!retired_ring->alive(), "exited publisher must retire");
    check(detail::shared_load(ring->reader(reader.reader).token) == 0,
          "later topic must release dead reader even when earlier Detach fails");
    const auto resumed = take_reservation(ring->reserve(closed));
    ring->abandon(resumed);
    const auto notification = receive_single_change(*manager, healthy_observer, healthy_observer_id);
    check(notification.operation == detail::Detach, "other recipients still receive Detach");
    auto failed_send = failed_observer.central->send(
        {control::Kind::Event, detail::message_bus_domain, detail::Detach});
    check(!failed_send, "failed notification closes its recipient");

    // Exact budgets and one Publisher per topic make leaked registry entries or
    // accounting observable. Retained test mappings do not count as active Bus budget.
    const auto replacement = register_publisher(*manager, writer, writer_id, "a-first");
    check(replacement.id != first.id, "publisher capacity and shared budget must be reusable");
    // Drain the expected Attach from the healthy observer before its next request.
    check(receive_single_change(*manager, healthy_observer, healthy_observer_id).operation == detail::Attach,
          "replacement publisher attaches");
    const auto reused = register_subscriber(*manager, healthy_observer, healthy_observer_id, "z-last");
    check(reused.reader == reader.reader, "dead reader index must be reusable");
    manager->exited(failed_observer_id);
    manager->exited(healthy_observer_id);
    manager->exited(writer_id);
    ok(manager->drain_until(deadline()));
}
}

namespace vinc::message_bus::detail::testing {
thread_local std::function<void()> before_release_wait;
thread_local std::function<void()> before_count_claim;
thread_local std::function<void()> during_reader_copy;
thread_local std::function<void()> after_reader_collision;
thread_local std::function<void()> before_subscriber_lock;
thread_local std::function<void()> before_loan_close;
thread_local std::function<void()> loan_admission_contended;
thread_local bool subscriber_refreshed = false;
thread_local std::function<void()> after_source_snapshot;
thread_local std::function<void()> during_subscriber_retire;
thread_local std::function<void()> during_subscriber_stats;
thread_local std::function<void(Deadline)> after_release_wait;

Result<osal::SharedMemoryMapping> map_shared_memory(const osal::SharedMemory& memory,
    std::uint64_t bytes, osal::SharedMemoryAccess access, ErrorOperation operation) {
    if (failed_mapping.compare_exchange_strong(operation, ErrorOperation{})) {
        return std::unexpected(Error{osal::ErrorCode::ResourceExhausted, osal::ErrorOperation::MapSharedMemory});
    }

    return memory.map(bytes, access);
}

Result<std::uint64_t> publication_timestamp() noexcept {
    return clock_override ? *clock_override : vinc::unix_nanoseconds();
}

Result<void> notification_notify(osal::NotificationSender& sender, std::uint64_t owner) {
    if (before_notification) {
        before_notification();
    }
    ++notification_calls;
    if (failed_notification_owner.load() == owner) {
        return std::unexpected(Error{osal::ErrorCode::SystemError, osal::ErrorOperation::Notify});
    }
    return sender.notify();
}

bool reject_topology_admission() noexcept {
    return reject_page.exchange(false);
}

void checkpoint(FaultPoint point) {
    auto expected = point;
    if (armed.compare_exchange_strong(expected, FaultPoint::None)) {
        fault_hit.store(true);
        throw std::bad_alloc();
    }
}

void pending_remaining(std::size_t count) noexcept {
    remaining_pending.store(count);
}
}

#ifdef __linux__
// Link-time faults affect only this executable. All unarmed calls go to libc.
extern "C" int __real_ftruncate(int, off_t);
extern "C" int __wrap_ftruncate(int fd, off_t size) {
    if (ring_sizes_before_failure && --ring_sizes_before_failure == 0) {
        errno = ENOSPC;
        return -1;
    }
    if (native_counter_fault == CounterFault::Size || native_counter_fault == CounterFault::SizeAndUnlink) {
        errno = ENOSPC;
        return -1;
    }
    return __real_ftruncate(fd, size);
}

extern "C" int __real_shm_unlink(const char*);
extern "C" int __wrap_shm_unlink(const char* name) {
    if (!ring_unlink_denied.empty() && std::string_view(name).ends_with(ring_unlink_denied)) {
        errno = EACCES;
        return -1;
    }
    if (native_counter_fault == CounterFault::SizeAndUnlink) {
        errno = EACCES;
        return -1;
    }
    return __real_shm_unlink(name);
}

extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" void* __wrap_mmap(void* address, size_t length, int prot, int flags, int fd, off_t offset) {
    if (ring_maps_before_failure && --ring_maps_before_failure == 0) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    if (native_counter_fault == CounterFault::Map) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return __real_mmap(address, length, prot, flags, fd, offset);
}
#endif

int main(int argc, char** argv) {
    const char* phase = "startup";
    try {
        if (argc == 4 && std::string_view(argv[1]) == "subscriber-race") {
            phase = "subscriber race";
            test_subscriber_race(argv[2], argv[3]);
            return 0;
        }
        if (argc == 2) {
            const std::string_view scenario = argv[1];
            phase = argv[1];
            if (scenario == "subscriber-cost") {
                measure_subscriber_reads();
                return 0;
            }
            if (scenario == "dispatch-readiness") {
                test_loan_close_admission(true);
                test_loan_close_admission(false);
                test_loan_retirement(LoanRetirement::BeforeCallback);
                test_loan_retirement(LoanRetirement::AfterCallback);
                test_loan_retirement(LoanRetirement::Shutdown);
                test_dispatch_readiness();
                test_idle_dispatch_failure();
                return 0;
            }
            if (scenario == "subscriber-statistics") {
                test_subscriber_statistics();
                test_oversized_statistics();
                return 0;
            }
            if (scenario == "lazy-invalid-access") {
                LazyFixture fixture;
                auto publisher = fixture.advertise();
                auto empty = take(publisher.get_next());
                (void)*empty;
                return 1;
            }
            if (scenario == "lazy") {
                phase = "lazy generations";
                test_lazy_generations();
                phase = "lazy batch";
                test_lazy_batch();
                phase = "lazy mixed";
                test_lazy_mixed();
                phase = "lazy subscriber first";
                test_lazy_subscriber_first();
                phase = "lazy counter handoff";
                test_lazy_counter_race();
                phase = "lazy copy in flight";
                test_lazy_copy_race();
                phase = "lazy concurrent demand";
                test_lazy_concurrent_demand();
                phase = "lazy deferred open";
                test_lazy_deferred_open();
                phase = "lazy snapshot";
                test_subscriber_demand(bus::Allocation::Lazy);
                phase = "lazy invalid access";
                test_unavailable_access(argv[0]);
                return 0;
            }
            if (scenario == "eager-cost") {
                measure_eager_publisher();
                return 0;
            }
            if (scenario == "subscriber-demand") {
                test_subscriber_demand();
                test_subscriber_pages();
                test_subscriber_timeout();
                return 0;
            }
            if (scenario == "topic-queries") {
                test_topic_queries();
                test_prefix_changes();
                test_summary_timeout();
                test_summary_work_limit();
                phase = "central Lazy directory";
                test_lazy_directory();
                return 0;
            }
            if (scenario == "budget-mapping-failure") {
                // New Topic reservation order: counter, control, payload.
                constexpr unsigned counter = 1;
                constexpr unsigned control_region = 2;
                constexpr unsigned payload = 3;
                test_storage_failure(bus::ErrorOperation::CreateCounter, counter);
                test_storage_failure(bus::ErrorOperation::CreateControl, control_region);
                test_storage_failure(bus::ErrorOperation::CreatePayload, payload);
                test_storage_failure(bus::ErrorOperation::MapCounter);
                test_storage_failure(bus::ErrorOperation::MapControl);
                test_storage_failure(bus::ErrorOperation::MapPayload);
                return 0;
            }
            if (scenario == "network") {
                test_network_admission();
                test_network_demand();
                test_network_quarantine();
                test_network_commit_race();
                test_network_pages();
                return 0;
            }
            if (scenario == "images") {
                test_image_validation();
                test_image_notification_route();
                test_flag_recovery();
                test_retired_source_before_dispatch<true>(false);
                test_retired_source_before_dispatch<true>(true);
                test_confirmed_missing_source<true>(false);
                test_confirmed_missing_source<true>(true);
                return 0;
            }
            if (scenario == "demand-wire") {
                vinc::message_bus::detail::testing::report_demand_wire();
                return 0;
            }
            if (scenario == "topology-load") {
                vinc::message_bus::detail::testing::run_topology_load_tests();
                return 0;
            }
            constexpr std::size_t burst_topics = 80; // Exceeds the reliable channel's 64-frame queue.
            if (scenario == "topology-control") {
                test_paused_topology(true, 1);
                test_paused_topology(false, 1);
                return 0;
            }
            if (scenario == "topology-admission") {
                test_topology_admission_retry();
                return 0;
            }
            if (scenario == "topology-snapshot" || scenario == "topology-replace") {
                constexpr std::size_t multipage_topics = 160;
                test_paused_topology(true, multipage_topics, true, scenario == "topology-replace");
                vinc::message_bus::detail::testing::report_topology_storage();
                return 0;
            }
            if (scenario == "retired-source") {
                test_retired_source_before_dispatch(false);
                test_retired_source_before_dispatch(true);
                return 0;
            }
            if (scenario == "confirmed-source") {
                test_confirmed_missing_source(false);
                test_confirmed_missing_source(true);
                return 0;
            }
            if (scenario == "topology-attach" || scenario == "topology-detach") {
                test_paused_topology(scenario == "topology-attach", burst_topics);
                return 0;
            }
            if (scenario == "timely-request" || scenario == "expired-request") {
                test_request_after_release_ack(scenario == "expired-request");
                return 0;
            }
            if (scenario == "reservation-control") {
                test_publisher_reservation(0);
                return 0;
            }
            if (scenario == "reservation-rollback") {
                test_second_ring_reserve(false);
                test_second_ring_reserve(true);
                test_publisher_reservation(2, true);
#ifdef __linux__
                for (unsigned allocation : {1u, 2u}) {
                    for (bool deny_unlink : {false, true}) {
                        test_native_ring_rollback(false, allocation, deny_unlink);
                        test_native_ring_rollback(true, allocation, deny_unlink);
                    }
                }
#endif
                return 0;
            }
            if (scenario == "reservation-ring-control" || scenario == "reservation-ring-payload") {
                test_publisher_reservation(scenario == "reservation-ring-control" ? 1 : 2);
                return 0;
            }
        }
        if (argc == 2 && std::string_view(argv[1]) == "counter-registration") {
            phase = "counter registration rollback";
            test_subscriber_keeps_counter();
            test_counter_reactivation();
            test_counter_registration(CounterFault::None);
            test_counter_registration(CounterFault::Reserve);
            test_counter_registration(CounterFault::None, true);
            test_counter_registration(CounterFault::Retire, true);
            test_counter_registration(CounterFault::RetireAllocation, true);
#ifdef __linux__
            test_counter_registration(CounterFault::Size);
            test_counter_registration(CounterFault::SizeAndUnlink);
            test_counter_registration(CounterFault::Map);
#endif
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "notification-snapshots") {
            phase = "notification snapshot contracts";
            vinc::message_bus::detail::testing::run_notification_snapshot_tests();
            test_notification_install_catchup();
            std::cout << "PASS: notification snapshot contracts\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "shared-budget") {
            phase = "shared budget";
            test_shared_budget();
            std::cout << "PASS: live quota, exact accounting, read failure and release\n";
            return 0;
        }
        phase = "test_publication_notification_failure()";
        test_publication_notification_failure();
        phase = "reader timeout rollback";
        test_reader_timeout();
        phase = "test_publication_times()";
        test_publication_times();
        phase = "test_topic_discovery()";
        test_topic_discovery();
        phase = "test_publisher_defaults()";
        test_publisher_defaults();
        phase = "test_topic_limit_read_failure()";
        test_topic_limit_read_failure();
        phase = "test_malformed_discovery()";
        test_malformed_discovery();
        phase = "test_client_topic_separators()";
        test_client_topic_separators();
        phase = "test_manager_topic_separators()";
        test_manager_topic_separators();
        phase = "test_readonly_timeout()";
        test_readonly_timeout();
        phase = "test_missing_release_ack()";
        test_missing_release_ack();
        phase = "test_submitted_mutation_timeout()";
        test_submitted_mutation_timeout();
        phase = "test_send_failure()";
        test_send_failure();
        phase = "test_advertise_failure(FaultPoint::ResponseCopy)";
        test_advertise_failure(FaultPoint::ResponseCopy);
        phase = "test_advertise_failure(FaultPoint::DescriptorDecode)";
        test_advertise_failure(FaultPoint::DescriptorDecode);
        phase = "test_advertise_failure(FaultPoint::PublisherAttach)";
        test_advertise_failure(FaultPoint::PublisherAttach);
        phase = "test_subscribe_failure(FaultPoint::ResponseCopy)";
        test_subscribe_failure(FaultPoint::ResponseCopy);
        phase = "test_subscribe_failure(FaultPoint::AttachmentDecode)";
        test_subscribe_failure(FaultPoint::AttachmentDecode);
        phase = "test_malformed_advertise(MalformedReply::Truncated)";
        test_malformed_advertise(MalformedReply::Truncated);
        phase = "test_malformed_advertise(MalformedReply::Schema)";
        test_malformed_advertise(MalformedReply::Schema);
        phase = "test_malformed_advertise(MalformedReply::ZeroId)";
        test_malformed_advertise(MalformedReply::ZeroId);
        phase = "test_malformed_advertise(MalformedReply::Dimensions)";
        test_malformed_advertise(MalformedReply::Dimensions);
        phase = "test_notification_capacity()";
        test_notification_capacity();
        phase = "test_notification_topology()";
        test_notification_topology();
        phase = "release confirmation";
        test_release_confirmation(false);
        test_release_confirmation(true);
        phase = "release backpressure";
        test_release_backpressure();
        phase = "release ordering";
        test_release_fence();
        phase = "batch ownership";
        test_batch_ownership();
        phase = "test_registration_capacity_reuse()";
        test_registration_capacity_reuse();
        phase = "test_exit_cleanup(FaultPoint::DetachEncode)";
        test_exit_cleanup(FaultPoint::DetachEncode);
        phase = "test_exit_cleanup(FaultPoint::DetachSend)";
        test_exit_cleanup(FaultPoint::DetachSend);
        phase = "test_exit_cleanup(FaultPoint::None)";
        test_exit_cleanup(FaultPoint::None);
        std::cout << "PASS: Bus transaction rollback and failure-safe exit cleanup\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << phase << ": " << error.what() << '\n';
        return 1;
    }
}
