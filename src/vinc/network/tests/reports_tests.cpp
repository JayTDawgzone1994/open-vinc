#include "exchange.hpp"

#include <vinc/message_bus/detail/query_protocol.hpp>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc::network;
using namespace std::chrono_literals;
namespace bus = vinc::message_bus;
namespace control = vinc::control;
namespace config = vinc::config;

void check(bool ok, const char* label) {
    if (!ok) {
        throw std::runtime_error(label);
    }
}

// Only catalog lookup needs a central response. The real Client holds its
// send lock until it waits for the response, so receive on another thread.
struct Fixture {
    std::shared_ptr<bus::Client> client;
    std::jthread reply;

    Fixture() {
        bus::detail::ControlTransport transport;
        transport.close = [] {};
        transport.send = [this](control::Frame request) -> vinc::Result<void> {
            check(request.operation == bus::detail::QueryTopics, "unexpected Bus request");
            control::Reader input(request.payload);
            check(input.u32() == bus::detail::query_version, "query version");
            check(!input.u64() && input.string().empty(), "unfiltered query");
            const auto cursor = input.string();
            const auto continuation = bus::detail::query_cursor({}, "catalog", "@third/image");
            check(continuation && input.done() && (cursor.empty() || cursor == *continuation), "private cursor");

            control::Frame response{control::Kind::Response, request.domain, request.operation, request.request};
            auto& body = response.payload;
            control::put_u32(body, bus::detail::result_success);
            control::put_u32(body, bus::detail::query_version);
            control::put_u32(body, 1);
            check(control::put_string(body, cursor.empty() ? "@third/image" : "image").has_value(), "topic");
            control::put_u64(body, 42);
            control::put_u32(body, 1);
            check(control::put_string(body, cursor.empty() ? *continuation : "").has_value(), "cursor");

            reply = std::jthread([this, frame = std::move(response)]() mutable {
                // A rejected reply also fails the caller's bounded list request.
                (void)bus::detail::RuntimeAccess::receive(*client, std::move(frame));
            });
            return {};
        };
        auto result = bus::detail::RuntimeAccess::create(std::move(transport));
        check(result.has_value(), "create Client");
        client = std::move(*result);
    }

    ~Fixture() {
        if (reply.joinable()) {
            reply.join();
        }
        bus::detail::RuntimeAccess::shutdown(*client);
    }
};

constexpr Connection connection = 1;

void deliver(Exchange& target, const wire::Bytes& frame) {
    wire::Reader reader(frame);
    check(target.frame(connection, reader), "frame rejected");
}

void flush(Link& source, Exchange& target) {
    while (!source.control.empty()) {
        deliver(target, source.control.front());
        source.control.pop_front();
    }
}

void catalog(bus::Client& client) {
    Exchange server(client);
    Exchange browser(client);
    auto& source = server.links[connection];
    auto& receiver = browser.links[connection];
    receiver.peer = {"peer", 300, 1};
    auto page = [&]() {
        wire::Writer request(wire::Kind::List);
        request.u64(receiver.catalog_next);
        deliver(server, request.take());
        check(source.control.size() == 1, "one catalog response");
        receiver.list_pending = true;
        flush(source, browser);
    };

    page();
    check(receiver.catalog_next && receiver.catalog.contains("next=") &&
        !receiver.catalog.contains("third"), "an all-import page hides the continuation key");
    page();
    check(!receiver.catalog_next && receiver.catalog.contains("image hash=42 type=unknown type"),
        "cursor continues to a local entry");

    wire::Writer stale(wire::Kind::List);
    stale.u64(1);
    auto bytes = stale.take();
    wire::Reader input(bytes);
    check(!server.frame(connection, input), "stale cursor");
}

void subscribe(Exchange& receiver, Exchange& sender, Id vid = 300) {
    auto& source = sender.links[connection];
    auto& target = receiver.links[connection];
    source.peer = {"client", 400, 1};
    target.peer = {"peer", vid, 1};

    while (target.incoming.size() < receiver.demands.size()) {
        const auto before = target.incoming.size();
        receiver.reconcile(target);
        check(target.incoming.size() > before, "subscription progress");
        flush(target, sender);
    }
}

void source_burst(bus::Client& client) {
    Exchange sender(client);
    Exchange receiver(client);
    constexpr auto publishers = config::message_bus_default_publishers_per_topic;
    constexpr Id streams = config::network_control_frames / publishers;
    static_assert(streams * (publishers + 1) > config::network_control_frames);
    for (Id id = 1; id <= streams; ++id) {
        const auto topic = "@peer/burst" + std::to_string(id);
        receiver.demands[topic] = {topic, 42, id};
    }
    subscribe(receiver, sender);
    auto& source = sender.links.at(connection);
    auto& target = receiver.links.at(connection);
    for (auto& [id, stream] : source.outgoing_streams) {
        auto& feed = *stream.feed;
        feed.status = wire::Status::Active;
        for (Id key = 1; key <= publishers; ++key) {
            auto& publisher = feed.publishers[key];
            publisher.name = "camera";
            publisher.stats.max_message_bytes = 1024;
            publisher.stats.effective_slots = 4;
        }
        source.schedule_sources(id, stream);
        source.schedule_sources(id, stream);
    }
    check(source.pending_sources.size() == streams && source.control.empty(), "coalesced source changes");
    for (Id index = 0; index < streams * (publishers + 1); ++index) {
        deliver(receiver, sender.next_frame(source));
        check(!source.failed && source.control.size() <= publishers, "bounded announcement burst");
    }
    for (const auto& [id, topic] : target.incoming) {
        check(topic.sources.size() == publishers, "every source announced");
    }

    for (auto& [id, stream] : source.outgoing_streams) {
        stream.feed->publishers.clear();
        stream.feed->status = wire::Status::Waiting;
        source.schedule_sources(id, stream);
    }
    receiver.demands.erase("@peer/burst1");
    receiver.reconcile(target);
    flush(target, sender);
    check(!source.pending_sources.contains(1), "cancellation removes queued sources");
    deliver(receiver, sender.next_frame(source));
    for (Id index = 0; index < (streams - 1) * (publishers + 1); ++index) {
        deliver(receiver, sender.next_frame(source));
    }
    check(!source.failed && target.cancelling.empty(), "cancelled while retirement pending");
    for (const auto& [id, topic] : target.incoming) {
        check(topic.sources.empty() && topic.status == wire::Status::Waiting, "every source retired");
    }
}

void lifetime(bus::Client& client) {
    Exchange sender(client);
    Exchange receiver(client);
    const std::string name = "@peer/counter";
    receiver.demands[name] = {name, 42, 1};
    check(receiver.describe(name, {"peer"}).contains("name conflict"), "conflicting destination");
    subscribe(receiver, sender);
    auto& source = sender.links.at(connection);
    auto& target = receiver.links.at(connection);
    auto& incoming = *target.incoming.at(1).meter;
    auto& outgoing = *source.outgoing_streams.at(1).meter;
    const Id origin = incoming.generation;
    const Id sender_origin = outgoing.generation;
    const auto now = Clock::now();
    incoming.local.record(false, now);
    outgoing.local.record(true, now);
    outgoing.bus_losses = 7;
    outgoing.bus_oversized = 13;
    sender.reports(now + 2s);
    receiver.reports(now + 2s);
    deliver(receiver, sender.next_frame(source));
    auto received = receiver.next_frame(target);
    deliver(sender, received);
    check(incoming.remote.total.dropped == 1 && outgoing.remote.total.completed == 1,
        "per-direction newest completed second");
    check(incoming.remote_bus_losses == 7 && incoming.remote_bus_oversized == 13 &&
        incoming.remote.total.completed == 0 && incoming.remote.recent.dropped == 1,
        "source diagnostics stay outside network counts");
    check(sender.describe("@client/counter").contains("bus_lost=7 bus_oversized=13") &&
        receiver.describe(name).contains("bus_lost=7 bus_oversized=13"), "both peers expose source skips");
    received.back() = std::byte{1};
    wire::Reader invalid(received);
    check(!sender.frame(connection, invalid), "receiver cannot report source diagnostics");
    check(receiver.describe(name, {"peer"}).contains("name conflict, connected"), "retain connected peer");
    incoming.last_remote = now - config::network_io_timeout;
    check(receiver.describe(name).contains("peer send unknown") &&
        !receiver.describe(name).contains("bus_oversized="), "stale summary hides remote source counts");

    receiver.detach(connection);
    sender.detach(connection);
    check(receiver.describe(name).contains("disconnected receive") &&
        sender.describe("@client/counter").contains("disconnected send"), "disconnected stats visible");
    check(sender.describe("@client/counter").contains("bus_lost=7 bus_oversized=13"),
        "disconnected sender retains source counts");
    subscribe(receiver, sender);
    auto& resumed = receiver.links.at(connection);
    check(resumed.incoming.at(1).meter->generation == origin &&
        resumed.incoming.at(1).meter->local.read(now + 3s).total.completed == 1, "same VID resumes");
    check(receiver.describe(name).contains("peer send unknown"), "reconnect invalidates remote age");

    receiver.demands.clear();
    receiver.reconcile(resumed);
    flush(resumed, sender);
    flush(sender.links.at(connection), receiver);
    check(sender.describe("") == "no matching streams", "cancel clears totals");
    receiver.demands[name] = {name, 42, 2};
    subscribe(receiver, sender);
    check(sender.links.at(connection).outgoing_streams.at(2).meter->generation != sender_origin,
        "new demand resets origin");
    const auto replacement = resumed.incoming.at(2).meter->generation;
    receiver.detach(connection);
    sender.detach(connection);
    subscribe(receiver, sender, 301);
    check(receiver.links.at(connection).incoming.at(2).meter->generation != replacement, "new VID resets origin");
    receiver.detach(connection);
    receiver.reports(Clock::now() + config::network_statistics_retention + 1s);
    check(!receiver.describe(name).contains("disconnected"), "evict expired summaries");
}

void data_priority(bus::Client& client) {
    Exchange sender(client);
    Exchange receiver(client);
    receiver.demands["@peer/sample"] = {"@peer/sample", 42, 1};
    subscribe(receiver, sender);
    auto& link = sender.links.at(connection);

    vinc::MessageArray<std::int32_t> array;
    check(array.resize(1).has_value(), "resize test image");
    auto snapshot = array.snapshot();
    check(snapshot.has_value(), "snapshot test image");
    auto image = std::make_unique<bus::detail::ReceivedImage>();
    image->image = std::move(*snapshot);
    image->publisher_id = 1;
    // This fixture directly supplies the queue. No payload budget was
    // charged, so the synthetic image's payload_capacity remains zero.
    auto shared = std::make_shared<SharedImage>(std::move(image));
    constexpr auto burst = config::network_work_per_cycle;
    for (std::size_t i = 0; i <= burst; ++i) {
        link.pending.push_back({1, i + 1, shared});
        ++shared->queued;
    }
    sender.reports(Clock::now());
    for (std::size_t i = 0; i < burst; ++i) {
        auto bytes = sender.next_frame(link);
        wire::Reader frame(bytes);
        check(frame.kind == wire::Kind::Data && wire::data(frame), "data gets the first turn");
        link.sent();
    }
    check(wire::Reader(sender.next_frame(link)).kind == wire::Kind::Report,
        "continuous data leaves one summary turn");
    check(wire::Reader(sender.next_frame(link)).kind == wire::Kind::Data, "resume data");
    link.sent();
}

void batches(bus::Client& client) {
    Exchange sender(client);
    Exchange receiver(client);
    constexpr Id streams = 4097;
    for (Id id = 1; id <= streams; ++id) {
        const auto name = "@peer/sensor" + std::to_string(id);
        receiver.demands[name] = {name, 42, id};
    }
    subscribe(receiver, sender);
    auto& source = sender.links.at(connection);
    auto& target = receiver.links.at(connection);
    const auto now = Clock::now();
    for (auto& [id, stream] : source.outgoing_streams) {
        stream.meter->local.record(id % 2 == 0, now);
    }
    sender.reports(now + 2s);
    check(source.control.empty(), "summaries cannot fill the control queue");
    auto first = sender.next_frame(source);
    check(!first.empty() && first.size() <= max_frame_bytes, "bounded batch");
    auto broken = first;
    broken.pop_back();
    wire::Reader malformed(broken);
    check(!receiver.frame(connection, malformed) && target.incoming.at(1).meter->remote_order == 0,
        "reject partial batch without applying its prefix");
    deliver(receiver, first);
    std::size_t intervals = 1;
    for (;;) {
        auto frame = sender.next_frame(source);
        if (frame.empty()) {
            break;
        }
        ++intervals;
        check(frame.size() <= max_frame_bytes && intervals < config::network_control_frames / 2,
            "many streams share a frame");
        deliver(receiver, frame);
    }
    check(intervals > 1, "multiple batches");
    for (const auto& [id, stream] : target.incoming) {
        const auto counts = stream.meter->remote.total;
        check(counts.dropped == (id % 2 == 0) && counts.completed == (id % 2 != 0),
            "each demand has independent totals");
    }
    const auto updated = target.incoming.at(1).meter->last_remote;
    deliver(receiver, first);
    check(target.incoming.at(1).meter->last_remote == updated, "duplicate does not renew age");

    // A slow connection accepts one report per interval. Repeated ticks
    // refresh what will be sent, without accumulating or restarting pages.
    for (std::size_t i = 0; i < intervals; ++i) {
        source.control_frame(wire::Writer(wire::Kind::Ping).take());
        sender.reports(now + 3s + i * 1s);
        auto control_frame = sender.next_frame(source);
        check(wire::Reader(control_frame).kind == wire::Kind::Ping, "control has priority");
        deliver(receiver, sender.next_frame(source));
    }
    check(target.incoming.at(streams).meter->remote_order >= 2, "last demand gets a turn");
    check(receiver.describe("").contains("use network stats") &&
        receiver.describe("@peer/sensor4097").contains("sensor4097"), "bounded overview and exact lookup");
}
}

int main() {
    try {
        Fixture fixture;
        catalog(*fixture.client);
        source_burst(*fixture.client);
        lifetime(*fixture.client);
        data_priority(*fixture.client);
        batches(*fixture.client);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
