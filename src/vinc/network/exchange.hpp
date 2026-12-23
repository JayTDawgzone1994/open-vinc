#pragma once
#include "protocol.hpp"
#include <vinc/message_bus/detail/image_subscription.hpp>
#include <vinc/network/error.hpp>
#include <vinc/network/service.hpp>
#include <deque>
#include <map>
#include <set>

namespace vinc::network {
using Id = std::uint64_t;
// One copy can be queued to many sockets. All queue operations run on the
// service thread, including the last release on cancellation or disconnect.
struct SharedImage {
    message_bus::detail::ImageDelivery data;
    std::size_t queued = 0;
};
using Image = std::shared_ptr<SharedImage>;
using Demand = message_bus::detail::RemoteDemand;
using Source = message_bus::PublisherDiagnostics;

struct Meter {
    std::string peer;
    Statistics local;
    Deadline start = Clock::now();
    Deadline last_remote{};
    Deadline refresh{};
    Deadline expires = Deadline::max();
    Snapshot remote;
    Id order = 0;
    Id remote_order = 0;
    Id remote_generation = 0;
    Id generation = 0;
    Id bus_losses = 0;
    Id bus_oversized = 0;
    Id remote_bus_losses = 0;
    Id remote_bus_oversized = 0;
    bool dirty = true;
};

// Stored separately from the TCP generation. Reconnection can keep totals
// without keeping a Bus endpoint or any queued image alive.
struct MeterKey {
    Id vid;
    Id demand;
    bool sending;
    std::string topic;
    auto operator<=>(const MeterKey&) const = default;
};

struct Import {
    std::string name;
    Id maximum = 0;
    std::uint32_t slots = 0;
    Deadline progress = Deadline::max();
    wire::Assembly assembly;
    std::optional<message_bus::detail::ImagePublisher> writer;
    bool invalid = false;
    Deadline retry{};
};

struct Subscription {
    Demand demand;
    Deadline response = Deadline::max();
    std::shared_ptr<Meter> meter;
    wire::Status status = wire::Status::Waiting;
    std::map<Id, Import> sources;
    std::string failure;
};

struct Feed {
    std::string topic;
    Id schema;
    std::optional<message_bus::detail::ImageSubscriber> subscriber;
    std::map<Id, Source> publishers;
    std::map<Connection, Id> readers;
    wire::Status status = wire::Status::Waiting;
    Deadline refresh{};
    std::map<Id, Id> sequences;
    Id lost = 0;
    Id oversized = 0;
};

struct Export {
    Id subscribed_ns = 0;
    std::shared_ptr<Feed> feed;
    std::shared_ptr<Meter> meter;
    std::set<Id> announced;
    std::optional<wire::Status> reported;
};

struct Outgoing {
    Id demand;
    Id sequence;
    Image message;
    std::uint32_t offset = 0;
};

struct Link {
    wire::Identity peer{};
    std::string expected;
    Address remote;
    Direction direction = Direction::Inbound;
    bool connected = false;
    bool failed = false;
    Deadline received = Clock::now();
    Deadline ping{};
    std::deque<wire::Bytes> control;
    std::map<Id, Subscription> incoming;
    std::map<Id, Export> outgoing_streams;
    // At most one pending comparison per live demand. Capture the latest
    // source set only when this peer has room to transmit it.
    std::set<Id> pending_sources;
    Id source_cursor = 0;
    std::map<Id, Deadline> cancelling;
    std::deque<Outgoing> pending;
    std::shared_ptr<Meter> completion;
    std::size_t held = 0;
    std::string catalog;
    std::string catalog_cursor;
    Id catalog_next = 0;
    // Only the issuing side may know the actual local Bus continuation key.
    Id issued_cursor = 0;
    std::string catalog_after;
    bool list_pending = false;
    Deadline list_until{};
    Deadline report_due{};
    Id report_cursor = 0;
    bool report_sending = false;
    std::size_t data_since_report = 0;

    bool control_frame(wire::Bytes bytes);
    void schedule_sources(Id, const Export&);
    void sent();
};

// Single-owner accounting shared by incoming assemblies and outgoing copies.
class PayloadBudget {
public:
    bool reserve(Link&, std::size_t);
    void release(Link&, std::size_t);
    void enqueue(Link&, Outgoing, Meter&);
    void remove_pending(Link&, Id demand, Id publisher = 0);
    void dequeue(Link&, const Image&);
private:
    std::size_t retained_ = 0;
};

class Exchange {
public:
    explicit Exchange(message_bus::Client& client) : client_(client) {}
    std::map<Connection, Link> links;
    Service::MessageName lookup = nullptr;
    std::map<std::string, Demand> demands;
    std::string failure;

    bool frame(Connection, wire::Reader&);
    void detach(Connection);
    void maintain(Deadline);
    wire::Bytes next_frame(Link&);
    bool pump();
    void reports(Deadline);
    std::string describe(std::string_view filter, const std::set<std::string>& conflicts = {});
    void reconcile(Link&);
private:
    message_bus::Client& client_;
    using FeedKey = std::pair<std::string, Id>;
    std::map<FeedKey, std::shared_ptr<Feed>> feeds_;
    // Active streams own their meters. Only disconnected streams enter these
    // two indexes, so reconnect and oldest-first eviction are both bounded.
    std::map<MeterKey, std::shared_ptr<Meter>> retained_meters_;
    std::map<std::pair<Deadline, Id>, MeterKey> expiry_;
    std::map<std::string, Demand> scanning_;
    std::string after_;
    Deadline next_scan_{};
    FeedKey last_feed_;
    PayloadBudget payload_;
    Id generation_ = 0;

    void scan(Deadline);
    void account_reader(Feed&);
    void update(Feed&, Deadline);
    void publish(Feed&, Image);
    void unsubscribe(Connection, Id, bool disconnected = false);
    void retire(Link&, Import&);
    bool receive(Link&, const wire::Chunk&);
    void commit(Subscription&, Import&);
    void retain(MeterKey, const std::shared_ptr<Meter>&);
    wire::Bytes next_report(Link&);
    bool subscribe(Connection, wire::Reader&);
    bool catalog(Link&, wire::Reader&);
    bool summary(Link&, wire::Reader&);
    std::shared_ptr<Meter> meter(const Link&, const std::string&, Id, bool);
};
}
