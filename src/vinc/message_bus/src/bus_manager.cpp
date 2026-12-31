// Central Message Bus registry and shared-memory owner. One worker serializes topology changes
// and process-exit cleanup; payload copies never pass through this BusManager.

#include <vinc/time.hpp>
#include <vinc/message_bus/detail/topology_protocol.hpp>
#include <vinc/message_bus/detail/diagnostics_protocol.hpp>
#include <vinc/message_bus/detail/connections_protocol.hpp>
#include <vinc/message_bus/detail/summary_protocol.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/message_bus/detail/notification_flag.hpp>
#include <vinc/control/channel.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <type_traits>
#ifdef VINC_MESSAGE_BUS_TESTING
#include "bus_test_hooks.hpp"
#endif

namespace vinc::message_bus::detail {
namespace {
vinc::Error io_resource(const vinc::Error& error, ErrorOperation operation) {
    return vinc::wrap_error(ErrorCode::Io, operation, error);
}

Result<std::uint64_t> ring_bytes(PublisherDefaults settings, std::uint32_t readers) {
    if (!settings.slots || settings.slots > maximum_ring_buffer_slots ||
        settings.max_message_bytes < minimum_message_bytes ||
        settings.max_message_bytes > SIZE_MAX - payload_alignment_mask) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Advertise});
    }

    const auto slots = (std::max)(minimum_ring_buffer_slots, settings.slots);
    const auto stride = RingBuffer::slot_stride(settings.max_message_bytes);
    if (stride > SIZE_MAX / slots) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Advertise});
    }

    const auto data_bytes = slots * stride;
    const auto metadata_bytes = RingBuffer::control_bytes(slots, readers);
    if (data_bytes > UINT64_MAX - metadata_bytes) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Advertise});
    }

    return data_bytes + metadata_bytes;
}
}

Result<void> validate_publisher_defaults(PublisherDefaults settings, const Limits& limits) {
    auto needed = ring_bytes(settings, limits.subscribers_per_topic);
    if (!needed) {
        return std::unexpected(needed.error());
    }

    if (*needed > UINT64_MAX - sizeof(SharedWord)) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Advertise});
    }

    return {};
}

Result<void> check_shared_budget(std::uint64_t used, std::uint64_t additional,
    std::uint64_t maximum, ErrorOperation operation) {
    if (additional == 0) {
        return {};
    }

    const bool overflow = additional > UINT64_MAX - used;
    const bool exceeded = maximum != 0 && (used > maximum || additional > maximum - used);
    if (overflow || exceeded) {
        return std::unexpected(Error{ErrorCode::ResourceExhausted, operation});
    }

    return {};
}

struct BusManager::Impl {
    using Records = std::vector<control::Bytes>;
    struct SavedTopic {
        Records records;
        std::size_t charge;
    };

    // A keyset cursor into the registry. Only a changed, unread Topic needs
    // its pre-change wire image. No snapshot pins shared memory or reader slots.
    struct Snapshot {
        explicit Snapshot(std::uint64_t boundary) : cut(boundary) {}
        std::uint64_t cut;
        std::string topic;
        std::size_t next_record = 0;
        bool finished_topic = false;
        bool final_page = false;
        bool superseded = false;
        std::map<std::string, SavedTopic> saved;
        std::size_t saved_bytes = 0;
    };

    struct Peer {
        std::shared_ptr<control::Session> session;
        std::uint64_t last_request = 0;
        std::string notification_name;
        // Optional notification control storage is retired with the confirmed
        // owner exit. It never consumes RingBuffer payload admission.
        std::shared_ptr<NotificationFlagMapping> flag;
        // Only populated after the receiving Host has opened this generation.
        control::Bytes confirmed_flag;
        // Authenticated by the central Manager, never from a Subscribe payload.
        std::string module_name;
        bool network_service = false;
        // A network registration can end before the service closes its handle.
        // Track exactly those IDs for one authenticated generation so the later
        // release is idempotent without accepting arbitrary stale or foreign IDs.
        std::map<std::uint64_t, std::uint16_t> network_handles;
        Peer(std::shared_ptr<control::Session> channel, std::string wakeup, std::uint64_t owner, std::string name)
            : session(std::move(channel)), notification_name(std::move(wakeup)),
              module_name(std::move(name)), cursor(owner) {}

        TopologySendCursor cursor;
        std::uint64_t revision = 0;
        std::uint64_t target = 0;
        TopologyMode mode = TopologyMode::Delta;
        bool snapshot_needed = false;
        std::size_t history_bytes = 0;
        std::deque<control::Bytes> history;
        std::deque<control::Bytes> pages;
        std::optional<Snapshot> snapshot;
    };

    struct Sub {
        std::uint64_t id;
        std::uint64_t owner;
        std::uint32_t index;
        bool notifications = false;
        bool export_only = false;
        // Only pre-existing Publishers with a nonzero NewOnly boundary need
        // storage. Later Publishers start at zero, even during snapshot repair.
        std::map<std::uint64_t, std::uint64_t> starting_floors;

        std::uint64_t floor(std::uint64_t publisher) const {
            const auto found = starting_floors.find(publisher);
            return found == starting_floors.end() ? 0 : found->second;
        }
    };

    // The registry key is the Publisher ID. Ownership and resolved options
    // belong to the registration, even when its storage is being retired.
    struct PublisherRegistration {
        std::uint64_t owner;
        std::string name;
        PublisherDefaults capacity;
        bool lazy;
        std::uint64_t epoch = 0;
        std::shared_ptr<RingBuffer> ring;

        std::uint64_t diagnostic_epoch() const {
            if (!ring) {
                return 0;
            }

            // Eager descriptors use zero on the data path. Monitoring reserves
            // zero for idle and sees a single lifetime per Eager registration.
            return lazy ? epoch : 1;
        }
    };
    using Publishers = std::map<std::uint64_t, PublisherRegistration>;

    struct Topic {
        std::string name;
        std::uint64_t schema = 0;
        // First active remote subscription ID, stable until the last leaves.
        std::uint64_t demand_id = 0;
        TopicCounter counter;
        Publishers publishers;
        std::map<std::uint64_t, Sub> subscribers;
        // Ordered membership groups keep Attach/Detach work local to this Topic.
        std::map<std::uint64_t, std::set<std::uint64_t>> local_readers;
        std::vector<bool> used;
        // Preserve retired reader/source losses while this topic still exists.
        std::uint64_t lost = 0;
        std::uint64_t overwrites = 0;
        std::uint64_t oversized = 0;
    };

    struct Work {
        std::uint64_t owner = 0;
        std::string name;
        std::shared_ptr<control::Session> session;
        control::Frame frame;
        bool exit = false;
        std::string notification_name;
        bool network_service = false;
        std::function<void()> read_registry{};
    };

    std::shared_ptr<vinc::detail::ResourceNames> resources;
    Limits limits;
    PublisherDefaultsSource defaults;
    TopicLimitSource topic_limit;
    SharedBudgetSource shared_budget;
    std::uint64_t next_id = 1;
    std::uint64_t allocated = 0;
    const std::string query_generation = shared_name('q');
    std::size_t history_bytes = 0;
    std::set<std::uint64_t> snapshot_hosts;
    std::set<std::uint64_t> ready_hosts;
    std::set<std::uint64_t> blocked_hosts;
    Deadline retry_at = Deadline::max();
    std::map<std::uint64_t, TopologyAck> queued_receipts; // protected by mutex
    std::map<std::uint64_t, TopologyStatus> status; // protected by mutex
    std::map<std::string, Topic> topics;
    // The worker owns all three maps. Topic names are immutable, and map
    // nodes stay at stable addresses until the last endpoint leaves.
    using TopicIndex = std::map<std::string_view, std::reference_wrapper<const Topic>>;
    TopicIndex subscribed_topics;
    TopicIndex in_use_topics;
    std::map<std::uint64_t, Peer> peers;
    // Only the worker touches topics/peers/allocated. This mutex protects the work
    // queue, stopping flag and pending_work; it is released before OS or Socket work.
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Work> work;
    bool stopping = false;
    // Configured under mutex before any submissions, immutable thereafter.
    bool submitted = false;
    std::string network_name;
    std::size_t pending_work = 0;
    std::optional<RegistrationCleanupFailure> last_cleanup; // protected by mutex
    std::thread worker;

    explicit Impl(Limits settings, std::shared_ptr<vinc::detail::ResourceNames> names,
                  PublisherDefaultsSource source, TopicLimitSource limit_source, SharedBudgetSource budget_source)
        : resources(std::move(names)), limits(settings), defaults(std::move(source)),
          topic_limit(std::move(limit_source)), shared_budget(std::move(budget_source)) {
    }

    void record_rollback(Error primary, RegistrationCleanupFailure&& failure) {
        if (failure.counter || failure.control || failure.payload) {
            failure.primary = primary;
            std::lock_guard lock(mutex);
            last_cleanup = std::move(failure);
        }
    }

    void start_worker() {
        worker = std::thread([this] {
            run();
        });
    }

    ~Impl() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            cv.notify_all();
        }

        if (worker.joinable()) {
            worker.join();
        }
    }

    void send(std::uint64_t owner, control::Frame frame) {
        auto peer = peers.find(owner);
        if (peer == peers.end()) {
            return;
        }

        if (!peer->second.session->send(std::move(frame))) {
            peer->second.session->close();
        }
    }

    void response(const Work& item, vinc::Result<control::Bytes> body) {
        control::Frame frame{control::Kind::Response, message_bus_domain, item.frame.operation,
                             item.frame.request};
        if (body) {
            control::put_u32(frame.payload, result_success);
            frame.payload.insert(frame.payload.end(), body->begin(), body->end());
        } else {
            frame.payload = encode_failure(body.error());
        }

        if (browsing_operation(item.frame.operation) || item.frame.operation == CheckSource ||
            item.frame.operation == PrepareNotificationFlag) {
            // Reads and idempotent flag preparation can time out and retry.
            // Congestion on an optional reply must not disconnect a Module.
            (void)item.session->send(std::move(frame));
            return;
        }

        send(item.owner, std::move(frame));
    }

    Result<std::uint64_t> read_shared_budget(ErrorOperation operation) {
        if (!shared_budget) {
            return limits.max_shared_bytes;
        }

        auto current = shared_budget();
        if (!current) {
            return std::unexpected(io_resource(current.error(), operation));
        }

        return *current;
    }

    // One registry worker owns admission. Neither the launch name nor the direction
    // can be supplied by a payload in place of the authenticated endpoint.
    static std::string read_dedicated_key(control::Reader& reader, const Work& item) {
        const auto peer = reader.string();
        const auto topic = reader.string();
        if (!valid_peer_name(item.name) || !valid_peer_name(peer) || !valid_local_topic(topic)) {
            return {};
        }
        if (item.frame.operation == AdvertiseDedicated) {
            return dedicated_key(item.name, peer, topic);
        }
        return dedicated_key(peer, item.name, topic);
    }

    static std::string resolve_endpoint(const Work& item, const std::string& name, bool publishing) {
        if (!name.starts_with('!')) {
            return name;
        }
        const auto address = dedicated_address(name);
        if (!address.valid() || !valid_peer_name(item.name)) {
            return {};
        }
        if (publishing) {
            return dedicated_key(item.name, address.peer, address.topic);
        }
        return dedicated_key(address.peer, item.name, address.topic);
    }

    vinc::Result<Topic*> topic(const std::string& name, std::uint64_t schema, ErrorOperation operation) {
        if (!valid_topic_key(name) || !schema) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::CreateTopic));
        }

        auto it = topics.find(name);
        if (it != topics.end()) {
            if (name.starts_with('!')) {
                const bool occupied = operation == ErrorOperation::Advertise ?
                    !it->second.publishers.empty() : !it->second.subscribers.empty();
                if (occupied) {
                    return std::unexpected(Error{ErrorCode::EndpointAlreadyRegistered, operation});
                }
            }

            if (it->second.schema != schema) {
                return std::unexpected(vinc::make_error(ErrorCode::TypeMismatch, ErrorOperation::CreateTopic));
            }

            return &it->second;
        }

        auto maximum = limits.max_topics;
        if (topic_limit) {
            auto current = topic_limit();
            if (!current) {
                return std::unexpected(io_resource(current.error(), ErrorOperation::CreateTopic));
            }

            maximum = *current;
        }

        const bool count_exhausted = maximum != 0 && topics.size() >= maximum;
        if (count_exhausted) {
            return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::CreateTopic));
        }

        Topic topic_state;
        topic_state.name = name;
        topic_state.schema = schema;
        topic_state.used.resize(name.starts_with('!') ? 1 : limits.subscribers_per_topic);
        auto [added, _] = topics.emplace(name, std::move(topic_state));
        return &added->second;
    }

    void release_counter(Topic& topic) {
        if (topic.counter.name().empty()) {
            return;
        }

        // A failed seal retains both the authoritative mapping and its charge.
        if (topic.counter.seal_and_release()) {
            allocated -= sizeof(SharedWord);
        }
    }

    void release_idle_counter(Topic& topic) {
        if (!topic.subscribers.empty()) {
            return;
        }

        for (const auto& [_, publisher] : topic.publishers) {
            if (publisher.ring) {
                return;
            }
        }
        release_counter(topic);
    }

    // The worker serializes admission. Newly created rings stay local until
    // registration succeeds. An existing counter never belongs to this attempt.
    struct Admission {
        Impl& bus;
        Topic& topic;
        bool created_counter = false;
        std::uint64_t bytes = 0;

        Result<void> prepare(std::uint64_t ring_bytes, ErrorOperation operation) {
            const bool need_counter = topic.counter.name().empty();
            if (!need_counter && ring_bytes == 0) {
                return {};
            }

            auto budget = bus.read_shared_budget(operation);
            if (!budget) {
                return std::unexpected(budget.error());
            }

            const auto extra = need_counter ? sizeof(SharedWord) : 0;
            auto combined = check_shared_budget(ring_bytes, extra, 0, operation);
            if (!combined) {
                return std::unexpected(combined.error());
            }

            bytes = ring_bytes + extra;
            auto admitted = check_shared_budget(bus.allocated, bytes, *budget, operation);
            if (!admitted || !need_counter) {
                return admitted;
            }

            RegistrationCleanupFailure cleanup;
            auto counter = topic.counter.activate(bus.resources, cleanup.counter);
            if (!counter) {
                bus.record_rollback(counter.error(), std::move(cleanup));
                return std::unexpected(counter.error());
            }

            created_counter = true;
            return {};
        }

        void commit() noexcept {
            bus.allocated += bytes;
            created_counter = false;
        }

        ~Admission() {
            if (created_counter && !topic.counter.seal_and_release()) {
                bus.allocated += sizeof(SharedWord);
            }
        }
    };

    // Stage only membership transitions inside the registration transaction.
    // A failed allocation must not leave an index pointing at a pruned Topic.
    void index_registration(const Topic& topic, ConnectionRole role) {
        if (role == ConnectionRole::Subscriber && topic.subscribers.empty()) {
            subscribed_topics.emplace(topic.name, std::cref(topic));
            if (!topic.publishers.empty()) {
                in_use_topics.emplace(topic.name, std::cref(topic));
            }
        }
        if (role == ConnectionRole::Publisher && topic.publishers.empty() && !topic.subscribers.empty()) {
            in_use_topics.emplace(topic.name, std::cref(topic));
        }
    }

    // Use committed membership on rollback and on every form of removal,
    // including cascading retirements of remote interests and confirmed exit.
    void unindex_registration(const Topic& topic, ConnectionRole role) {
        if (role == ConnectionRole::Subscriber && topic.subscribers.empty()) {
            subscribed_topics.erase(topic.name);
            in_use_topics.erase(topic.name);
        }
        if (role == ConnectionRole::Publisher && topic.publishers.empty() && !topic.subscribers.empty()) {
            in_use_topics.erase(topic.name);
        }
    }

    void prune() {
        for (auto it = topics.begin(); it != topics.end();) {
            if (it->second.publishers.empty() && it->second.subscribers.empty()) {
                if (!it->second.counter.name().empty()) {
                    allocated -= sizeof(SharedWord);
                }
                it = topics.erase(it);
            } else {
                ++it;
            }
        }
    }

    void publish_status(std::uint64_t owner, const Peer& peer, bool progressed) {
        std::lock_guard lock(mutex);
        auto& value = status[owner];
        value.applied = peer.cursor.applied();
        value.target = peer.revision;
        if (progressed || value.last_progress == Deadline{}) {
            value.last_progress = std::chrono::steady_clock::now();
        }
    }

    void clear_history(Peer& peer) {
        history_bytes -= peer.history_bytes;
        peer.history.clear();
        peer.history_bytes = 0;
    }

    void queue_change(std::uint64_t owner, std::uint32_t kind, const control::Bytes& body) {
        auto found = peers.find(owner);
        if (found == peers.end()) {
            return;
        }
        auto& peer = found->second;
        if (peer.revision == UINT64_MAX || body.size() + topology_record_header > topology_page_capacity) {
            peer.session->close();
            return;
        }
        ++peer.revision;
        const auto bytes = topology_record_header + body.size();
        if (!peer.snapshot_needed) {
            if (peer.history.size() >= config::message_bus_topology_history_records ||
                bytes > config::message_bus_topology_history_bytes - peer.history_bytes ||
                bytes > config::message_bus_topology_total_history_bytes - history_bytes) {
                clear_history(peer);
                peer.snapshot_needed = true;
            } else {
                control::Bytes record;
                append_topology_record(record, kind, body);
                peer.history.push_back(std::move(record));
                peer.history_bytes += bytes;
                history_bytes += bytes;
            }
        }
        if (peer.pages.empty()) {
            ready_hosts.insert(owner);
        }
        publish_status(owner, peer, false);
    }

    // One Publisher descriptor serves all of this Host's reader leases.
    template<class Emit>
    static void source_records(const Descriptor& descriptor, std::span<const TopologyReader> readers, Emit emit) {
        while (!readers.empty()) {
            const auto count = (std::min)(topology_group_readers, readers.size());
            auto encoded = encode_source_group(descriptor, readers.first(count));
            emit(std::move(encoded));
            readers = readers.subspan(count);
        }
    }

    static Result<control::Bytes> subscriber_count_record(const Topic& topic, std::uint64_t publisher) {
        control::Bytes body;
        control::put_u64(body, publisher);
        control::put_u32(body, static_cast<std::uint32_t>(topic.subscribers.size()));
        const auto& entry = topic.publishers.at(publisher);
        if (entry.lazy && entry.ring) {
            // Self-contained so snapshot repair can skip any number of activations.
            auto encoded = encode_descriptor(body, entry.ring->descriptor);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }
        }
        return body;
    }

    // Each receiver description is a separate, pageable record. Never expand
    // the maximum-size Advertise reply or the per-Publisher route record.
    static control::Bytes flag_record(std::uint64_t owner, const Peer& peer) {
        control::Bytes body;
        control::put_u64(body, owner);
        (void)control::put_string(body, peer.flag->name());
        return body;
    }

    template<class Emit>
    void for_flag_targets(const Topic& topic, Emit emit) const {
        for (const auto& [owner, ids] : topic.local_readers) {
            const auto& peer = peers.at(owner);
            if (!peer.confirmed_flag.empty() && std::ranges::any_of(ids, [&](auto id) {
                    return topic.subscribers.at(id).notifications;
                })) {
                emit(peer.confirmed_flag);
            }
        }
    }

    // At most one Topic is encoded in temporary workspace. Its size is bounded
    // by admitted readers, Publishers and the control route/descriptor limits.
    Result<Records> snapshot_records(const Topic& topic, std::uint64_t owner, std::uint64_t cut) const {
        Records result;
        const auto add = [&](auto kind, const control::Bytes& body) {
            append_topology_record(result.emplace_back(), kind, body);
        };
        std::vector<TopologyReader> local;
        const auto group = topic.local_readers.find(owner);
        if (group != topic.local_readers.end()) {
            for (auto id : group->second) {
                if (id <= cut) {
                    local.push_back({id, topic.subscribers.at(id).index, 0});
                }
            }
        }
        for (const auto& [id, publisher] : topic.publishers) {
            if (id > cut) {
                break;
            }
            for (auto& reader : local) {
                reader.floor = topic.subscribers.at(reader.subscription).floor(id);
            }
            std::optional<Error> failure;
            if (!local.empty()) {
                if (!publisher.ring) {
                    return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::EncodeTopology});
                }

                source_records(publisher.ring->descriptor, local, [&](auto encoded) {
                    if (encoded) {
                        add(Attach, *encoded);
                    } else {
                        failure = encoded.error();
                    }
                });
                if (failure) {
                    return std::unexpected(*failure);
                }
            }
            if (publisher.owner == owner) {
                control::Bytes body;
                control::put_u64(body, id);
                const auto routes = notification_routes(topic);
                body.insert(body.end(), routes.begin(), routes.end());
                add(NotificationRoutesChanged, body);
                for_flag_targets(topic, [&](const auto& record) { add(NotificationFlagTarget, record); });
                auto demand = subscriber_count_record(topic, id);
                if (!demand) {
                    return std::unexpected(demand.error());
                }

                add(SubscriberCountChanged, *demand);
            }
        }
        return result;
    }

    void discard_saved(Snapshot& snapshot) {
        history_bytes -= snapshot.saved_bytes;
        snapshot.saved_bytes = 0;
        snapshot.saved.clear();
    }

    // Save the unread version before a removal or a route mutation. New endpoint
    // IDs are above the cut and need no undo. On budget pressure the outgoing
    // page remains valid; the next staged ACK permits a fresh transfer serial.
    void preserve_topic(const Topic& topic) {
        for (auto owner : snapshot_hosts) {
            auto& peer = peers.at(owner);
            auto& snapshot = *peer.snapshot;
            if (snapshot.superseded || snapshot.final_page || topic.name < snapshot.topic ||
                (topic.name == snapshot.topic && snapshot.finished_topic) || snapshot.saved.contains(topic.name)) {
                continue;
            }
            if (!topic.local_readers.contains(owner) && std::ranges::none_of(topic.publishers, [owner](const auto& entry) {
                    return entry.second.owner == owner;
                })) {
                continue;
            }
            try {
                auto records = snapshot_records(topic, owner, snapshot.cut);
                if (!records) {
                    peer.session->close();
                    continue;
                }
#ifdef VINC_MESSAGE_BUS_TESTING
                testing::checkpoint(testing::FaultPoint::SnapshotHistory);
#endif
                std::size_t charge = topic.name.size() + sizeof(SavedTopic);
                for (const auto& record : *records) {
                    charge += record.size() + sizeof(control::Bytes);
                }
                if (charge <= config::message_bus_topology_history_bytes - snapshot.saved_bytes &&
                    charge <= config::message_bus_topology_total_history_bytes - history_bytes) {
                    snapshot.saved.emplace(topic.name, SavedTopic{std::move(*records), charge});
                    history_bytes += charge;
                    snapshot.saved_bytes += charge;
                    continue;
                }
            } catch (const std::bad_alloc&) {
                // The current wire page already owns its bytes. Recovery needs
                // no extra undo record and cannot interfere with endpoint cleanup.
            }
            discard_saved(snapshot);
            snapshot.superseded = true;
        }
    }

    void next_snapshot_page(std::uint64_t owner, Peer& peer) {
        auto& snapshot = *peer.snapshot;
        auto& page = peer.pages.emplace_back();
        if (snapshot.topic.empty()) {
            control::Bytes cut;
            control::put_u64(cut, snapshot.cut);
            append_topology_record(page, snapshot_cut, cut);
        }
        for (;;) {
            auto live = snapshot.finished_topic ? topics.upper_bound(snapshot.topic) : topics.lower_bound(snapshot.topic);
            auto saved = snapshot.finished_topic ? snapshot.saved.upper_bound(snapshot.topic)
                                                 : snapshot.saved.lower_bound(snapshot.topic);
            if (live == topics.end() && saved == snapshot.saved.end()) {
                snapshot.final_page = true;
                return;
            }

            const bool use_saved = saved != snapshot.saved.end() && (live == topics.end() || saved->first <= live->first);
            snapshot.topic = use_saved ? saved->first : live->first;
            snapshot.finished_topic = false;
            Records scratch;
            if (!use_saved) {
                auto result = snapshot_records(live->second, owner, snapshot.cut);
                if (!result) {
                    peer.session->close();
                    return;
                }
                scratch = std::move(*result);
            }
            const auto& records = use_saved ? saved->second.records : scratch;
            while (snapshot.next_record < records.size()) {
                const auto& record = records[snapshot.next_record];
                if (record.size() > topology_page_capacity - page.size()) {
                    return;
                }
                page.insert(page.end(), record.begin(), record.end());
                ++snapshot.next_record;
            }
            if (use_saved) {
                snapshot.saved_bytes -= saved->second.charge;
                history_bytes -= saved->second.charge;
                snapshot.saved.erase(saved);
            }
            snapshot.next_record = 0;
            snapshot.finished_topic = true;
        }
    }

    void prepare_transfer(std::uint64_t owner, Peer& peer) {
        peer.target = peer.revision;
        if (peer.snapshot_needed) {
            peer.mode = TopologyMode::Snapshot;
            peer.snapshot.emplace(next_id - 1);
            snapshot_hosts.insert(owner);
            next_snapshot_page(owner, peer);
            peer.snapshot_needed = false;
        } else {
            peer.mode = TopologyMode::Delta;
            for (const auto& record : peer.history) {
                if (peer.pages.empty() || peer.pages.back().size() + record.size() > topology_page_capacity) {
                    peer.pages.emplace_back();
                }
                auto& page = peer.pages.back();
                page.insert(page.end(), record.begin(), record.end());
            }
        }
        clear_history(peer);
    }

    void send_page(std::uint64_t owner, Peer& peer) {
        if (peer.pages.empty()) {
            if (peer.snapshot) {
                next_snapshot_page(owner, peer);
            } else {
                if (!peer.snapshot_needed && peer.history.empty()) {
                    return;
                }
                prepare_transfer(owner, peer);
                if (!peer.cursor.start(peer.target)) {
                    peer.session->close();
                    return;
                }
            }
        }
        if (!peer.cursor.ready_to_send()) {
            return;
        }
        const bool final = peer.snapshot ? peer.snapshot->final_page : peer.pages.size() == 1;
        const auto base = peer.mode == TopologyMode::Snapshot ? 0 : peer.cursor.applied();
        auto encoded = encode_topology_page({peer.cursor.id(), base, peer.target, peer.mode, final, peer.pages.front()});
        if (!encoded) {
            peer.session->close();
            return;
        }
        Result<void> sent;
#ifdef VINC_MESSAGE_BUS_TESTING
        if (testing::reject_topology_admission()) {
            sent = std::unexpected(Error{control::ErrorCode::Backpressure, control::ErrorOperation::Send});
        } else
#endif
        {
            sent = peer.session->send({control::Kind::Event, message_bus_domain, SyncPage, 0, std::move(*encoded)});
        }
        if (sent) {
            peer.cursor.sent(final);
        } else if (sent.error().is(control::ErrorCode::Backpressure)) {
            blocked_hosts.insert(owner);
            if (retry_at == Deadline::max()) {
                retry_at = std::chrono::steady_clock::now() + config::message_bus_topology_send_retry;
            }
        } else {
            peer.session->close();
        }
    }

    void flush_pages() {
        if (std::chrono::steady_clock::now() >= retry_at) {
            ready_hosts.merge(blocked_hosts);
            blocked_hosts.clear();
            retry_at = Deadline::max();
        }
        for (const auto owner : ready_hosts) {
            auto found = peers.find(owner);
            if (found != peers.end()) {
                try {
                    send_page(owner, found->second);
                } catch (const std::bad_alloc&) {
                    found->second.session->close();
                }
            }
        }
        ready_hosts.clear();
#ifdef VINC_MESSAGE_BUS_TESTING
        // Sample only in the private test build, on the registry's owning worker.
        std::size_t prepared_bytes = 0;
        std::size_t saved_bytes = 0;
        for (const auto& [owner, peer] : peers) {
            for (const auto& page : peer.pages) {
                prepared_bytes += page.size();
            }
            if (peer.snapshot) {
                saved_bytes += peer.snapshot->saved_bytes;
            }
        }
        testing::topology_storage(history_bytes, prepared_bytes, saved_bytes);
#endif
    }

    void receipt(std::uint64_t owner, Peer& peer, const control::Frame& frame) {
        auto ack = decode_topology_ack(frame.payload);
        if (!ack) {
            peer.session->close();
            return;
        }
        auto action = peer.cursor.acknowledge(*ack);
        if (!action) {
            peer.session->close();
            return;
        }
        if (*action == AckAction::IgnoreOld) {
            return;
        }
        const bool replace = *action == AckAction::NextPage && peer.snapshot && peer.snapshot->superseded;
        if (replace) {
            peer.cursor.supersede_staged();
        }
        if (peer.snapshot && (*action == AckAction::Finished || *action == AckAction::RestartSnapshot || replace)) {
            discard_saved(*peer.snapshot);
            peer.snapshot.reset();
            snapshot_hosts.erase(owner);
        }
        if (*action == AckAction::RestartSnapshot || replace) {
            peer.pages.clear();
            clear_history(peer);
            peer.snapshot_needed = true;
        } else {
            peer.pages.pop_front();
        }
        publish_status(owner, peer, true);
        ready_hosts.insert(owner);
    }

    void notify_detached(std::uint64_t owner, std::uint64_t publisher, const Topic& topic) noexcept {
        try {
#ifdef VINC_MESSAGE_BUS_TESTING
            testing::checkpoint(testing::FaultPoint::DetachEncode);
#endif
            const auto& ids = topic.local_readers.at(owner);
            auto it = ids.begin();
            std::size_t remaining = ids.size();
            while (remaining) {
                const auto count = (std::min)(remaining, topology_group_readers);
                control::Bytes body;
                control::put_u64(body, publisher);
                control::put_u32(body, static_cast<std::uint32_t>(count));
                for (std::size_t index = 0; index < count; ++index) {
                    control::put_u64(body, *it++);
                }
#ifdef VINC_MESSAGE_BUS_TESTING
                testing::checkpoint(testing::FaultPoint::DetachSend);
#endif
                queue_change(owner, Detach, body);
                remaining -= count;
            }
        } catch (...) {
            peers.at(owner).session->close();
        }
    }

    static void collect_reader(Topic& topic_state, RingBuffer& ring, std::uint32_t index) {
        const auto& reader = ring.reader(index);
        topic_state.lost += shared_load(reader.lost_messages);
        topic_state.overwrites += shared_load(reader.overwrite_events);
        topic_state.oversized += shared_load(reader.oversized_messages);
    }

    void retire_ring(Topic& topic_state, RingBuffer& ring, std::uint64_t publisher) {
        ring.retire();
        for (auto& [_, subscriber] : topic_state.subscribers) {
            collect_reader(topic_state, ring, subscriber.index);
            subscriber.starting_floors.erase(publisher);
        }
        allocated -= ring.shared_bytes();
    }

    void remove_publisher(Topic& topic_state, Publishers::iterator it) {
        preserve_topic(topic_state);
        const auto publisher = it->first;
        // Keep the central mapping alive through Detach even after removing the ID.
        auto ring = std::move(it->second.ring);
        if (ring) {
            retire_ring(topic_state, *ring, publisher);
        }
        topic_state.publishers.erase(it);
        unindex_registration(topic_state, ConnectionRole::Publisher);
        release_idle_counter(topic_state);
        for (const auto& [owner, _] : topic_state.local_readers) {
            notify_detached(owner, publisher, topic_state);
        }

        if (topic_state.publishers.empty()) {
            // A retiring ring cannot be reused by a writer. Export leases on
            // that mapping may finish independently without retaining its schema.
            for (auto sub = topic_state.subscribers.begin(); sub != topic_state.subscribers.end();) {
                if (sub->second.export_only) {
                    remove_subscriber(topic_state, sub++);
                } else {
                    ++sub;
                }
            }
        }
    }

    // Deduplicate callback destinations by their central-approved process generation.
    control::Bytes notification_routes(const Topic& topic_state, std::uint64_t enabling = 0) const {
        std::map<std::uint64_t, std::string> destinations;
        for (const auto& [_, subscriber] : topic_state.subscribers) {
            auto peer = peers.find(subscriber.owner);
            if ((subscriber.notifications || subscriber.id == enabling) &&
                peer != peers.end() && !peer->second.notification_name.empty()) {
                destinations.emplace(subscriber.owner, peer->second.notification_name);
            }
        }
        control::Bytes bytes;
        control::put_u32(bytes, static_cast<std::uint32_t>(destinations.size()));
        for (const auto& [owner, name] : destinations) {
            control::put_u64(bytes, owner);
            // Names originate in central resource admission and have a 24-byte bound.
            (void)control::put_string(bytes, name);
        }
        return bytes;
    }

    // One Module generation has one wakeup endpoint, including when several
    // of its independent subscriptions enable callbacks for the same Topic.
    static bool has_notification_owner(const Topic& topic, std::uint64_t owner) {
        return std::ranges::any_of(topic.subscribers, [owner](const auto& entry) {
            return entry.second.owner == owner && entry.second.notifications;
        });
    }

    // Count-only changes must not rebuild notification senders or wake readers.
    void update_publishers(const Topic& topic_state, Operation change) noexcept {
        for (const auto& [id, publisher] : topic_state.publishers) {
            try {
                if (change == SubscriberCountChanged) {
                    auto demand = subscriber_count_record(topic_state, id);
                    if (!demand) {
                        auto peer = peers.find(publisher.owner);
                        if (peer != peers.end()) {
                            peer->second.session->close();
                        }
                        continue;
                    }

                    queue_change(publisher.owner, change, *demand);
                    continue;
                }

#ifdef VINC_MESSAGE_BUS_TESTING
                testing::checkpoint(testing::FaultPoint::NotificationRoutesEncode);
#endif
                const auto routes = notification_routes(topic_state);
                control::Frame frame{control::Kind::Event, message_bus_domain, NotificationRoutesChanged};
                control::put_u64(frame.payload, id);
                frame.payload.insert(frame.payload.end(), routes.begin(), routes.end());
                queue_change(publisher.owner, NotificationRoutesChanged, frame.payload);
            } catch (...) {
                // Match Detach's existing topology-failure boundary: a recipient
                // that cannot receive consistent routes is disconnected, while
                // confirmed-exit reader reclamation continues for other owners.
                auto peer = peers.find(publisher.owner);
                if (peer != peers.end()) {
                    peer->second.session->close();
                }
            }
        }
    }

    // Ordered by subscription ID within one Topic. Do not enumerate the App graph.
    Result<control::Bytes> list_subscribers(const Work& item) const {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::SubscribersInfo};
        control::Reader request(item.frame.payload);
        const auto name = request.string();
        const auto after = request.u64();
        auto ceiling = request.u64();
        if (!request.done() || !valid_subscriber_topic(name) ||
            (after == 0 ? ceiling != 0 : after >= ceiling)) {
            return std::unexpected(invalid);
        }

        const auto found = topics.find(resolve_endpoint(item, name, true));
        control::Bytes body;
        if (found == topics.end() || found->second.subscribers.empty()) {
            control::put_u64(body, ceiling);
            control::put_u32(body, 0);
            control::put_u32(body, 0);
            return body;
        }

        const auto& subscribers = found->second.subscribers;
        if (ceiling == 0) {
            ceiling = subscribers.rbegin()->first;
        }
        auto first = subscribers.upper_bound(after);
        auto end = first;
        std::uint32_t count = 0;
        while (end != subscribers.end() && end->first <= ceiling && count < subscribers_per_page) {
            ++end;
            ++count;
        }

        control::put_u64(body, ceiling);
        control::put_u32(body, count);
        control::put_u32(body, end != subscribers.end() && end->first <= ceiling ? 1 : 0);
        for (auto it = first; it != end; ++it) {
            const auto owner = it->second.owner;
            const auto peer = peers.find(owner);
            if (peer == peers.end()) {
                return std::unexpected(invalid);
            }

            control::put_u64(body, it->first);
            control::put_u64(body, owner);
            auto encoded = control::put_string(body, peer->second.module_name);
            if (!encoded) {
                return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::SubscribersInfo, encoded.error()));
            }
        }
        return body;
    }

    // The receiver requests its own flag, maps it, then confirms. Both
    // requests are idempotent so an optional response lost to backpressure
    // never requires closing an otherwise healthy Session.
    Result<control::Bytes> prepare_notification_flag(const Work& item) {
        control::Reader reader(item.frame.payload);
        const auto confirm = reader.u32();
        auto& peer = peers.at(item.owner);
        if (!reader.done() || confirm > 1 || (confirm && !peer.flag)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::PrepareNotificationFlag});
        }
        if (peer.notification_name.empty()) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::PrepareNotificationFlag});
        }

        if (!peer.flag) {
            const auto subscribed = std::ranges::any_of(topics, [&](const auto& entry) {
                const auto& topic = entry.second;
                return topic.local_readers.contains(item.owner) && has_notification_owner(topic, item.owner);
            });
            if (!subscribed) {
                return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::PrepareNotificationFlag});
            }

            RegistrationCleanupFailure cleanup{};
            auto created = NotificationFlagMapping::create(item.owner, resources, cleanup.control);
            if (!created) {
                record_rollback(created.error(), std::move(cleanup));
                return std::unexpected(created.error());
            }
            peer.flag = std::move(*created);
        }

        if (confirm && peer.confirmed_flag.empty()) {
            // Existing routes can predate the parallel loop. One announcement
            // per interested publishing Host covers all of its Publishers.
            std::set<std::uint64_t> publishers;
            for (const auto& [_, topic] : topics) {
                if (topic.local_readers.contains(item.owner) && has_notification_owner(topic, item.owner)) {
                    for (const auto& entry : topic.publishers) {
                        publishers.insert(entry.second.owner);
                    }
                }
            }
            auto record = flag_record(item.owner, peer);
            for (const auto owner : publishers) {
                queue_change(owner, NotificationFlagTarget, record);
            }
            peer.confirmed_flag = std::move(record);
        }

        return flag_record(item.owner, peer);
    }

    Result<control::Bytes> enable_notifications(const Work& item) {
        control::Reader reader(item.frame.payload);
        const auto id = reader.u64();
        if (!reader.done()) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::EnableNotifications});
        }
        for (auto& [_, topic_state] : topics) {
            auto found = topic_state.subscribers.find(id);
            if (found != topic_state.subscribers.end() && found->second.owner == item.owner) {
                if (has_notification_owner(topic_state, item.owner) || peers.at(item.owner).notification_name.empty()) {
                    found->second.notifications = true;
                    return control::Bytes{};
                }
                const auto routes = notification_routes(topic_state, id);
                // Reserve the largest encoded Descriptor, so subscriber-first
                // registration also fits a later Advertise response. This is a
                // wire ceiling, separate from the configured reader capacity.
                constexpr auto descriptor_fixed_bytes = 6 * sizeof(std::uint64_t) + 2 * sizeof(std::uint32_t);
                constexpr auto descriptor_text_bytes = 4 * (sizeof(std::uint32_t) + maximum_name_bytes);
                constexpr auto route_budget = control::max_payload - response_status_bytes -
                                              2 * sizeof(std::uint32_t) - descriptor_fixed_bytes - descriptor_text_bytes;
                if (routes.size() > route_budget) {
                    return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::EnableNotifications});
                }

                preserve_topic(topic_state);
                found->second.notifications = true;
                update_publishers(topic_state, NotificationRoutesChanged);
                const auto& peer = peers.at(item.owner);
                if (!peer.confirmed_flag.empty()) {
                    for (const auto& entry : topic_state.publishers) {
                        queue_change(entry.second.owner, NotificationFlagTarget, peer.confirmed_flag);
                    }
                }
                return control::Bytes{};
            }
        }
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::EnableNotifications});
    }

    // Called only after a quiescent unsubscribe or confirmed owner-process exit.
    // Clearing a live reader lease based only on a timeout would permit unsafe overwrite.
    void remove_subscriber(Topic& topic_state, std::map<std::uint64_t, Sub>::iterator it) {
        preserve_topic(topic_state);
        for (auto& [_, publisher] : topic_state.publishers) {
            collect_reader(topic_state, *publisher.ring, it->second.index);
            publisher.ring->reset_reader(it->second.index);
        }

        topic_state.used[it->second.index] = false;
        const auto owner = it->second.owner;
        const bool notifications = it->second.notifications;
        auto group = topic_state.local_readers.find(owner);
        group->second.erase(it->first);
        if (group->second.empty()) {
            topic_state.local_readers.erase(group);
        }
        topic_state.subscribers.erase(it);
        unindex_registration(topic_state, ConnectionRole::Subscriber);
        if (topic_state.subscribers.empty()) {
            if (topic_state.demand_id) {
                // Revoke before acknowledging unsubscribe. A later subscriber
                // receives a fresh lifetime and cannot see an old import ring.
                topic_state.demand_id = 0;
                while (!topic_state.publishers.empty()) {
                    remove_publisher(topic_state, topic_state.publishers.begin());
                }
            }

            // Every reader has quiesced. Owner-side loans pin their old mappings,
            // but can no longer publish to any future activation.
            for (auto& [id, publisher] : topic_state.publishers) {
                if (publisher.lazy && publisher.ring) {
                    retire_ring(topic_state, *publisher.ring, id);
                    publisher.ring.reset();
                }
            }
            release_idle_counter(topic_state);
        }
        update_publishers(topic_state, SubscriberCountChanged);
        auto peer = peers.find(owner);
        if (notifications && peer != peers.end() && !peer->second.notification_name.empty() &&
            !has_notification_owner(topic_state, owner)) {
            update_publishers(topic_state, NotificationRoutesChanged);
        }
    }

    void exited(std::uint64_t owner) {
        // The owner is a unique process generation, never a reusable OS PID.
        for (auto& [_, topic_state] : topics) {
            for (auto entry = topic_state.subscribers.begin(); entry != topic_state.subscribers.end();) {
                if (entry->second.owner == owner) {
                    auto removed = entry++;
                    remove_subscriber(topic_state, removed);
                } else {
                    ++entry;
                }
            }

            for (auto entry = topic_state.publishers.begin(); entry != topic_state.publishers.end();) {
                if (entry->second.owner == owner) {
                    auto removed = entry++;
                    remove_publisher(topic_state, removed);
                } else {
                    ++entry;
                }
            }
        }

        if (auto peer = peers.find(owner); peer != peers.end()) {
            clear_history(peer->second);
            if (peer->second.snapshot) {
                discard_saved(*peer->second.snapshot);
                snapshot_hosts.erase(owner);
            }
            peers.erase(peer);
        }
        ready_hosts.erase(owner);
        blocked_hosts.erase(owner);
        {
            std::lock_guard lock(mutex);
            status.erase(owner);
        }
        prune();
    }

    Descriptor registration_descriptor(const Topic& topic, std::uint64_t id,
                                       const PublisherRegistration& publisher) const {
        Descriptor descriptor;
        descriptor.id = id;
        descriptor.owner = publisher.owner;
        descriptor.rank = id;
        descriptor.schema = topic.schema;
        descriptor.slots = (std::max)(minimum_ring_buffer_slots, publisher.capacity.slots);
        descriptor.bytes = publisher.capacity.max_message_bytes;
        descriptor.readers = static_cast<std::uint32_t>(topic.used.size());
        descriptor.publisher = publisher.name;
        return descriptor;
    }

    Result<std::shared_ptr<RingBuffer>> create_ring(const Topic& topic, std::uint64_t id,
                                                    const PublisherRegistration& publisher) {
        if (publisher.epoch == UINT64_MAX) {
            return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Advertise});
        }

        auto descriptor = registration_descriptor(topic, id, publisher);
        if (publisher.lazy) {
            descriptor.epoch = publisher.epoch + 1;
        }
        if (!resources) {
            descriptor.control = shared_name('c');
            descriptor.data = shared_name('d');
        }
        descriptor.counter = topic.counter.name();

        RegistrationCleanupFailure cleanup;
        auto ring = RingBuffer::create(std::move(descriptor), resources, cleanup);
        if (!ring) {
            record_rollback(ring.error(), std::move(cleanup));
        }

        return ring;
    }

    void notify_attached(const Topic& topic_state, const Descriptor& published) {
        for (const auto& [owner, ids] : topic_state.local_readers) {
            try {
                std::vector<TopologyReader> local;
                local.reserve(ids.size());
                for (auto id : ids) {
                    local.push_back({id, topic_state.subscribers.at(id).index, 0});
                }
                source_records(published, local, [&](auto encoded) {
                    if (encoded) {
                        queue_change(owner, Attach, *encoded);
                    } else {
                        peers.at(owner).session->close();
                    }
                });
            } catch (const std::bad_alloc&) {
                peers.at(owner).session->close();
            }
        }
    }

    // Run on the BusManager worker. Validate schema and aggregate memory limits before
    // creating resources, then notify subscriptions of the resulting topology change.
    vinc::Result<control::Bytes> advertise(const Work& item) {
        control::Reader reader(item.frame.payload);
        control::Bytes body;
        const bool imported = item.frame.operation == ImportSource;
        const bool dedicated = item.frame.operation == AdvertiseDedicated;
        std::string name;
        if (dedicated) {
            name = read_dedicated_key(reader, item);
        } else {
            name = imported ? read_remote_address(reader) : reader.string();
        }
        const auto schema = reader.u64();
        const auto present = reader.u32();
        PublisherOptions options;
        if (present & publisher_slots_present) {
            options.slots = reader.u32();
        }
        if (present & publisher_bytes_present) {
            options.max_message_bytes = reader.u64();
        }
        auto publisher_name = imported ? reader.string() : item.name;
        const auto demand = imported ? reader.u64() : 0;
        const bool valid_slots = !options.slots || (*options.slots != 0 && *options.slots <= maximum_ring_buffer_slots);
        const bool valid_bytes = !options.max_message_bytes ||
            (*options.max_message_bytes >= minimum_message_bytes &&
             *options.max_message_bytes <= SIZE_MAX - payload_alignment_mask);
        if (!reader.done() || (present & ~publisher_options_mask) || !valid_slots || !valid_bytes ||
            publisher_name.empty() || publisher_name.size() > maximum_name_bytes ||
            publisher_name.find('\0') != publisher_name.npos || !valid_topic_separators(name) ||
            name.starts_with('@') != imported || name.starts_with('!') != dedicated ||
            (imported && (!demand || (present & publisher_lazy)))) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::Advertise));
        }

        // Preserve topic-identity errors while rejecting malformed identities
        // before the defaults source can read or repair any parameters.
        if (!valid_topic_key(name) || !schema) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::CreateTopic));
        }

        if (imported) {
            const auto subscribed = topics.find(name);
            if (subscribed == topics.end() || subscribed->second.demand_id != demand) {
                return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Advertise});
            }
        }

        PublisherDefaults settings;
        if ((!options.slots || !options.max_message_bytes) && defaults) {
            auto current = defaults();
            if (!current) {
                return std::unexpected(wrap_error(ErrorCode::Io, ErrorOperation::Advertise, current.error()));
            }

            settings = *current;
        }
        const auto requested = options.slots.value_or(settings.slots);
        const auto bytes = options.max_message_bytes.value_or(settings.max_message_bytes);
        auto ring_size = ring_bytes({requested, bytes}, dedicated ? 1 : limits.subscribers_per_topic);
        if (!ring_size) {
            return std::unexpected(ring_size.error());
        }

        auto found = topic(name, schema, ErrorOperation::Advertise);
        if (!found) {
            return std::unexpected(found.error());
        }

        auto& topic_state = **found;
        if (topic_state.publishers.size() >= limits.publishers_per_topic || next_id == UINT64_MAX) {
            return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::Advertise));
        }

        const auto id = next_id++;
        const bool lazy = (present & publisher_lazy) != 0;
        PublisherRegistration publisher{item.owner, std::move(publisher_name), {requested, bytes}, lazy, 0, {}};
        Admission admission{*this, topic_state};
        if (!lazy || !topic_state.subscribers.empty()) {
            auto prepared = admission.prepare(*ring_size, ErrorOperation::Advertise);
            if (!prepared) {
                return std::unexpected(prepared.error());
            }

            auto ring = create_ring(topic_state, id, publisher);
            if (!ring) {
                return std::unexpected(ring.error());
            }

            publisher.ring = std::move(*ring);
            publisher.epoch = publisher.ring->descriptor.epoch;
        }

        // An idle reply has dimensions and identity but no resource names.
        const auto published = publisher.ring ? publisher.ring->descriptor
                                               : registration_descriptor(topic_state, id, publisher);
        control::put_u32(body, requested);
        auto encoded = encode_descriptor(body, published);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }
        control::put_u32(body, static_cast<std::uint32_t>(topic_state.subscribers.size()));
        const auto routes = notification_routes(topic_state);
        body.insert(body.end(), routes.begin(), routes.end());
        if (body.size() + response_status_bytes > control::max_payload) {
            return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::Advertise});
        }

        auto& handles = peers.at(item.owner).network_handles;
        if (imported) {
            handles.emplace(id, ClosePublisher);
        }
        try {
            index_registration(topic_state, ConnectionRole::Publisher);
            topic_state.publishers.emplace(id, std::move(publisher));
        } catch (...) {
            unindex_registration(topic_state, ConnectionRole::Publisher);
            handles.erase(id);
            throw;
        }
        admission.commit();
        if (!topic_state.subscribers.empty()) {
            notify_attached(topic_state, published);
            for_flag_targets(topic_state, [&](const auto& body) {
                queue_change(item.owner, NotificationFlagTarget, body);
            });
        }
        return body;
    }

    // New rings are held off-registry until even the last attachment fits in
    // the response. Rollback only destroys this batch, never an active source.
    using Activations = std::map<std::uint64_t, std::shared_ptr<RingBuffer>>;

    Result<void> prepare_subscription(Admission& admission, Activations& pending) {
        auto& topic = admission.topic;
        std::uint64_t total = 0;
        for (const auto& [_, publisher] : topic.publishers) {
            if (publisher.ring) {
                continue;
            }

            auto size = ring_bytes(publisher.capacity, static_cast<std::uint32_t>(topic.used.size()));
            if (!size || *size > UINT64_MAX - total) {
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Subscribe});
            }

            total += *size;
        }

        const auto operation = topic.publishers.empty() ? ErrorOperation::CreateTopic : ErrorOperation::Subscribe;
        auto prepared = admission.prepare(total, operation);
        if (!prepared) {
            return std::unexpected(prepared.error());
        }

        for (const auto& [id, publisher] : topic.publishers) {
            if (!publisher.ring) {
                auto ring = create_ring(topic, id, publisher);
                if (!ring) {
                    return std::unexpected(wrap_error(static_cast<ErrorCode>(ring.error().code),
                                                      ErrorOperation::Subscribe, ring.error()));
                }

                pending.emplace(id, std::move(*ring));
            }
        }
        return {};
    }

    vinc::Result<control::Bytes> subscribe(const Work& item) {
        control::Reader reader(item.frame.payload);
        control::Bytes body;
        const bool remote = item.frame.operation == SubscribeRemote;
        const bool exporting = item.frame.operation == ExportSource;
        const bool dedicated = item.frame.operation == SubscribeLoaned;
        std::string name;
        if (dedicated) {
            name = read_dedicated_key(reader, item);
        } else {
            name = remote ? read_remote_address(reader) : reader.string();
        }
        const auto schema = reader.u64();
        const auto start = reader.u32();
        if (!reader.done() || start > 1) {
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Subscribe));
        }

        const auto& module_name = peers.at(item.owner).module_name;
        if (remote != name.starts_with('@') || name.starts_with('!') != dedicated || (dedicated && !start) ||
            !valid_topic_separators(name) || !item.owner || item.owner > max_module_owner ||
            module_name.empty() || module_name.size() > maximum_name_bytes ||
            module_name.find('\0') != module_name.npos) {
            return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::Subscribe));
        }

        if (remote && network_name.empty()) {
            return std::unexpected(Error{ErrorCode::NetworkDisabled, ErrorOperation::Subscribe});
        }
        if (remote && remote_instance(name) == network_name) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Subscribe});
        }
        if (exporting) {
            // A new connection must not replay messages retained before it opened.
            if (!start) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Subscribe});
            }

            // Never create a subscriber-only Topic for a remote interest.
            // Lookup and admission run on the same serialized registry worker.
            const auto existing = topics.find(name);
            if (existing == topics.end() || existing->second.publishers.empty()) {
                return std::unexpected(Error{ErrorCode::NoPublishedData, ErrorOperation::Subscribe});
            }
        }

        auto found = topic(name, schema, ErrorOperation::Subscribe);
        if (!found) {
            return std::unexpected(found.error());
        }

        auto& topic_state = **found;
        auto free_reader = std::find(topic_state.used.begin(), topic_state.used.end(), false);
        if (free_reader == topic_state.used.end() || next_id == UINT64_MAX) {
            return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::Subscribe));
        }

        Admission admission{*this, topic_state};
        Activations pending;
        auto prepared = prepare_subscription(admission, pending);
        if (!prepared) {
            return std::unexpected(prepared.error());
        }

        const auto index = static_cast<std::uint32_t>(free_reader - topic_state.used.begin());
        const auto id = next_id++;
        Sub subscription{id, item.owner, index, false, exporting, {}};
        control::put_u64(body, id);
        control::put_u32(body, static_cast<std::uint32_t>(topic_state.publishers.size()));
        for (const auto& [publisher_id, publisher] : topic_state.publishers) {
            auto& ring = publisher.ring ? *publisher.ring : *pending.at(publisher_id);
            const auto floor = start ? shared_load(ring.header().head) : 0;
            if (floor != 0) {
                subscription.starting_floors.emplace(publisher_id, floor);
            }
            auto attachment = encode_attachment(body, {ring.descriptor, index, floor});
            if (!attachment) {
                return std::unexpected(attachment.error());
            }
        }

        if (body.size() + response_status_bytes > control::max_payload) {
            return std::unexpected(
                vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::Subscribe));
        }

        // A pending Publisher snapshot must reflect its boundary, not this new reader.
        preserve_topic(topic_state);
        auto& handles = peers.at(item.owner).network_handles;
        auto [group, _] = topic_state.local_readers.try_emplace(item.owner);
        try {
            if (exporting) {
                handles.emplace(id, Unsubscribe);
            }
            group->second.insert(id);
            index_registration(topic_state, ConnectionRole::Subscriber);
            topic_state.subscribers.emplace(id, std::move(subscription));
        } catch (...) {
            unindex_registration(topic_state, ConnectionRole::Subscriber);
            handles.erase(id);
            group->second.erase(id);
            if (group->second.empty()) {
                topic_state.local_readers.erase(group);
            }
            throw;
        }
        for (auto& [source, ring] : pending) {
            auto& publisher = topic_state.publishers.at(source);
            publisher.epoch = ring->descriptor.epoch;
            publisher.ring = std::move(ring);
        }
        admission.commit();
        *free_reader = true;
        if (remote && !topic_state.demand_id) {
            topic_state.demand_id = id;
        }
        update_publishers(topic_state, SubscriberCountChanged);
        return body;
    }

    vinc::Result<control::Bytes> close_registration(const Work& item) {
        control::Reader reader(item.frame.payload);
        control::Bytes body;
        const auto id = reader.u64();
        if (!reader.done()) {
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::CloseRegistration));
        }

        for (auto& [_, topic_state] : topics) {
            if (item.frame.operation == ClosePublisher) {
                auto publisher = topic_state.publishers.find(id);
                if (publisher != topic_state.publishers.end() &&
                    publisher->second.owner == item.owner) {
                    remove_publisher(topic_state, publisher);
                    break;
                }
            } else {
                auto subscriber = topic_state.subscribers.find(id);
                if (subscriber != topic_state.subscribers.end() && subscriber->second.owner == item.owner) {
                    remove_subscriber(topic_state, subscriber);
                    break;
                }
            }
        }

        auto& handles = peers.at(item.owner).network_handles;
        if (auto handle = handles.find(id); handle != handles.end() && handle->second == item.frame.operation) {
            handles.erase(handle);
        }
        return body;
    }

    // The worker owns the registry for the entire validation and application.
    // Topic pointers stay valid until prune(), after all IDs have been retired.
    Topic* owned_topic(const EndpointRelease& release, std::uint64_t owner) {
        for (auto& [_, topic] : topics) {
            if (release.operation == Unsubscribe) {
                auto sub = topic.subscribers.find(release.id);
                if (sub != topic.subscribers.end() && sub->second.owner == owner) {
                    return &topic;
                }
            } else {
                auto pub = topic.publishers.find(release.id);
                if (pub != topic.publishers.end() && pub->second.owner == owner) {
                    return &topic;
                }
            }
        }
        return nullptr;
    }

    Result<control::Bytes> release_batch(const Work& item) {
        const Error invalid{ErrorCode::Protocol, ErrorOperation::CloseRegistration};
        control::Reader reader(item.frame.payload);
        const auto count = reader.u32();
        if (!count || count > maximum_releases_per_batch) {
            return std::unexpected(invalid);
        }

        auto& handles = peers.at(item.owner).network_handles;
        std::array<EndpointRelease, maximum_releases_per_batch> releases{};
        std::array<Topic*, maximum_releases_per_batch> owners{};
        for (std::size_t index = 0; index < count; ++index) {
            const auto operation = reader.u32();
            const auto id = reader.u64();
            if ((operation != Unsubscribe && operation != ClosePublisher) || !id) {
                return std::unexpected(invalid);
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                if (releases[prior].id == id) {
                    return std::unexpected(invalid);
                }
            }

            releases[index] = {static_cast<std::uint16_t>(operation), id};
            owners[index] = owned_topic(releases[index], item.owner);
            if (!owners[index]) {
                const auto handle = handles.find(id);
                if (handle == handles.end() || handle->second != operation) {
                    return std::unexpected(invalid);
                }
            }
        }
        if (!reader.done()) {
            return std::unexpected(invalid);
        }

        for (std::size_t index = 0; index < count; ++index) {
            const auto& release = releases[index];
            handles.erase(release.id);
            if (!owners[index]) {
                continue;
            }

            // An earlier removal in this very batch can revoke a later
            // import/export handle, even though validation found both active.
            auto& topic = *owners[index];
            if (release.operation == Unsubscribe) {
                const auto it = topic.subscribers.find(release.id);
                if (it != topic.subscribers.end()) {
                    remove_subscriber(topic, it);
                }
            } else {
                const auto it = topic.publishers.find(release.id);
                if (it != topic.publishers.end()) {
                    remove_publisher(topic, it);
                }
            }
        }

        // The reply promises capacity is reusable, including the last endpoint's Topic.
        prune();
        return control::Bytes{};
    }

    Result<control::Bytes> list_demands(const Work& item) const {
        control::Reader reader(item.frame.payload);
        const auto after = reader.string();
        if (!reader.done() || (!after.empty() && (!after.starts_with('@') || !valid_address(after)))) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopics});
        }

        // Remote keys share one ordered prefix. Walk only this range, even
        // when there are thousands of unrelated local Topics.
        auto it = after.empty() ? topics.lower_bound("@") : topics.upper_bound(after);
        const auto begin = it;
        std::uint32_t count = 0;
        while (it != topics.end() && it->first.starts_with('@') && count < topics_per_page) {
            ++it;
            ++count;
        }

        control::Bytes body;
        control::put_u32(body, count);
        for (auto entry = begin; entry != it; ++entry) {
            const auto& topic = entry->second;
            auto encoded = put_remote_address(body, topic.name, ErrorOperation::ListTopics);
            if (!encoded) {
                return std::unexpected(encoded.error());
            }

            control::put_u64(body, topic.schema);
            control::put_u64(body, topic.demand_id);
        }
        const bool more = it != topics.end() && it->first.starts_with('@');
        auto next = control::put_string(body, more ? std::prev(it)->first : std::string_view{});
        if (!next) {
            return std::unexpected(wrap_error(ErrorCode::CapacityExceeded, ErrorOperation::ListTopics, next.error()));
        }

        return body;
    }

    vinc::Result<control::Bytes> list_topics(const Work& item) {
        control::Reader reader(item.frame.payload);
        const auto after = reader.string();
        if (!reader.done() || !within_address_budget(after)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopics});
        }
        std::vector<TopicInfo> page;
        // Keep room for the status, count and a length-prefixed continuation.
        constexpr auto overhead = response_status_bytes + 2 * sizeof(std::uint32_t) + maximum_dedicated_key_bytes;
        static_assert(overhead + topic_row_bytes + maximum_dedicated_key_bytes <= control::max_payload);
        auto remaining = control::max_payload - overhead;
        auto iterator = topics.upper_bound(after);
        while (iterator != topics.end() && page.size() < topics_per_page) {
            if (!iterator->second.publishers.empty()) {
                const auto row_bytes = topic_row_bytes + iterator->first.size();
                if (row_bytes > remaining) {
                    break;
                }
                remaining -= row_bytes;
                page.push_back({iterator->first, iterator->second.schema,
                    static_cast<std::uint32_t>(iterator->second.publishers.size())});
            }
            ++iterator;
        }
        control::Bytes result;
        control::put_u32(result, static_cast<std::uint32_t>(page.size()));
        for (const auto& entry : page) {
            auto encoded = control::put_string(result, entry.name);
            if (!encoded) {
                return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::ListTopics, encoded.error()));
            }
            control::put_u64(result, entry.schema);
            control::put_u32(result, entry.publishers);
        }
        const std::string next = iterator != topics.end() && !page.empty() ? page.back().name : std::string{};
        auto encoded = control::put_string(result, next);
        if (!encoded) {
            return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::ListTopics, encoded.error()));
        }
        return result;
    }

    // Both projections must include retired losses and the same active readers.
    // Registry mutation is serialized here. Live counters remain independent samples.
    template<class Row>
    static Row sample_topic(const Topic& topic) {
        constexpr bool detailed = std::is_same_v<Row, TopicDiagnostics>;
        Row entry;
        entry.name = topic.name;
        entry.schema = topic.schema;
        entry.subscribers = static_cast<std::uint32_t>(topic.subscribers.size());
        entry.lost_messages = topic.lost;
        entry.oversized_messages = topic.oversized;
        if constexpr (detailed) {
            entry.overwrite_events = topic.overwrites;
        }

        entry.publishers.reserve(topic.publishers.size());
        for (const auto& [id, publisher] : topic.publishers) {
            const auto& ring = publisher.ring;
            const auto epoch = publisher.diagnostic_epoch();
            auto stats = idle_stats(publisher.capacity.slots, publisher.capacity.max_message_bytes);
            if (ring) {
                stats = ring->stats(publisher.capacity.slots);
            }
            if constexpr (detailed) {
                entry.publishers.push_back({id, publisher.owner, publisher.name, stats, epoch});
            } else {
                entry.publishers.push_back({id, stats.published, stats.collisions, stats.current_wait_ns, epoch});
            }

            if (!ring) {
                continue;
            }

            for (const auto& [_, subscriber] : topic.subscribers) {
                const auto& shared = ring->reader(subscriber.index);
                entry.lost_messages += shared_load(shared.lost_messages);
                if constexpr (detailed) {
                    entry.overwrite_events += shared_load(shared.overwrite_events);
                }
                entry.oversized_messages += shared_load(shared.oversized_messages);
            }
        }

        return entry;
    }

    // Return true only after finishing the range. Connection pages may resume
    // within a Topic, while list pages resume strictly after the previous name.
    enum class StartKey { Include, Exclude };

    template<class Visit>
    bool visit_topics(TopicVisibility visibility, const std::string& start, StartKey boundary, Visit visit,
                      std::string_view prefix = {}) const {
        const auto scan = [&](const auto& index) {
            auto it = boundary == StartKey::Include ? index.lower_bound(start) : index.upper_bound(start);
            // Check the range before asking for another row. An exact page boundary
            // at the end of a prefix must not manufacture a continuation.
            for (; it != index.end() && (prefix.empty() || it->first.starts_with(prefix)); ++it) {
                if (!visit(it->second)) {
                    return false;
                }
            }
            return true;
        };
        if (visibility == TopicVisibility::All) {
            return scan(topics);
        }

        return scan(visibility == TopicVisibility::Subscribed ? subscribed_topics : in_use_topics);
    }

    // Host and central reads share the scan and cursor rules. Summary rows
    // alone need to touch counters and charge per-reader work.
    template<class Page>
    Result<Page> scan_topics(const TopicQuery& query, TopicMatch match = TopicMatch::Contains) const {
        const bool by_prefix = match == TopicMatch::Prefix;
        // Keep central range cursors distinct from Host and substring cursors.
        const std::string range_generation = by_prefix ? "prefix:" + query_generation : std::string{};
        const auto& generation = by_prefix ? range_generation : query_generation;
        auto position = query_position(query);
        if (!position || (!position->generation.empty() && position->generation != generation)) {
            return std::unexpected(query_error());
        }
        if (by_prefix && !position->after.empty() && !position->after.starts_with(query.search)) {
            return std::unexpected(query_error());
        }

        Page page;
        SummaryBudget budget;
        std::size_t scanned = 0;
        // Registry keys stay valid throughout this worker turn. Avoid copying
        // every skipped name while scanning a sparse filter.
        const std::string* last = &position->after;
        const auto collect = [&](const Topic& topic) {
            if (scanned == query_scan_entries || page.topics.size() == query_page_entries) {
                return false;
            }

            const auto& name = topic.name;
            const bool selected = (by_prefix || name.contains(query.search)) &&
                                  (!query.schema || query.schema == topic.schema);
            if (selected) {
                if constexpr (std::is_same_v<Page, TopicSummaryPage>) {
                    if (!budget.admit(name.size(), topic.publishers.size(), topic.subscribers.size())) {
                        // Do not consume this key. The next page must start with it.
                        return false;
                    }

                    page.topics.push_back(sample_topic<TopicSummary>(topic));
                } else {
                    page.topics.push_back({name, topic.schema, static_cast<std::uint32_t>(topic.publishers.size())});
                }
            }

            last = &name;
            ++scanned;
            return true;
        };

        const bool seek = by_prefix && position->after.empty();
        const auto& start = seek ? query.search : position->after;
        const auto boundary = seek ? StartKey::Include : StartKey::Exclude;
        const std::string_view prefix = by_prefix ? std::string_view{query.search} : std::string_view{};
        if (!visit_topics(query.visibility, start, boundary, collect, prefix)) {
            auto cursor = query_cursor(query, generation, *last);
            if (!cursor) {
                return std::unexpected(cursor.error());
            }
            page.next = std::move(*cursor);
        }
        return page;
    }

    Result<std::optional<TopicDescription>> describe_topic(const TopicQuery& query) const {
        // Reuse the query codec but bind this cursor to the exact Topic and
        // a distinct method. Registration IDs increase across both roles, so
        // one exclusive position survives removals without rescanning a prefix.
        const auto generation = "describe:" + query_generation;
        std::uint64_t after = 0;
        if (!query.cursor.empty()) {
            auto position = query_position(query);
            if (!position || position->generation != generation) {
                return std::unexpected(summary_error());
            }

            const auto& text = position->after;
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, after);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !after || after >= next_id) {
                return std::unexpected(summary_error());
            }
        }

        auto found = topics.find(query.search);
        if (found == topics.end()) {
            return std::nullopt;
        }

        const auto& topic = found->second;
        TopicDescription page;
        page.name = topic.name;
        page.schema = topic.schema;
        auto writer = topic.publishers.upper_bound(after);
        auto reader = topic.subscribers.upper_bound(after);
        while (writer != topic.publishers.end() || reader != topic.subscribers.end()) {
            if (page.publishers.size() + page.subscribers.size() == query_page_entries) {
                auto next = query_cursor(query, generation, std::to_string(after));
                if (!next) {
                    return std::unexpected(summary_error());
                }
                page.next = std::move(*next);
                break;
            }

            if (reader == topic.subscribers.end() ||
                (writer != topic.publishers.end() && writer->first < reader->first)) {
                const auto& source = writer->second;
                auto stats = idle_stats(source.capacity.slots, source.capacity.max_message_bytes);
                if (source.ring) {
                    stats = source.ring->stats(source.capacity.slots);
                }
                page.publishers.push_back({
                    {writer->first, source.owner, source.name, stats, source.diagnostic_epoch()},
                    source.lazy ? Allocation::Lazy : Allocation::Eager});
                after = writer->first;
                ++writer;
            } else {
                const auto owner = reader->second.owner;
                auto peer = peers.find(owner);
                if (peer == peers.end()) {
                    return std::unexpected(Error{ErrorCode::WorkerFailed, ErrorOperation::InspectTopics});
                }
                page.subscribers.push_back({owner, peer->second.module_name, reader->first});
                after = reader->first;
                ++reader;
            }
        }
        return page;
    }

    Result<control::Bytes> query_topics(const Work& item) const {
        const bool diagnostics = item.frame.operation == QueryTopicDiagnostics;
        control::Reader reader(item.frame.payload);
        const auto visibility = read_visibility(reader);
        TopicQuery query;
        query.schema = reader.u64();
        query.search = reader.string();
        query.cursor = reader.string();
        if (!reader.done() || !visibility) {
            return std::unexpected(diagnostics ? summary_error() : query_error());
        }

        query.visibility = *visibility;
        if (diagnostics) {
            auto summaries = scan_topics<TopicSummaryPage>(query);
            if (!summaries) {
                return std::unexpected(summary_error());
            }
            return encode_summary_page(*summaries, query.visibility);
        }

        auto page = scan_topics<TopicPage>(query);
        if (!page) {
            return std::unexpected(page.error());
        }
        control::Bytes bytes;
        control::put_u32(bytes, query_header(query.visibility));
        control::put_u32(bytes, static_cast<std::uint32_t>(page->topics.size()));
        for (const auto& entry : page->topics) {
            auto encoded = control::put_string(bytes, entry.name);
            if (!encoded) {
                return std::unexpected(query_error());
            }
            control::put_u64(bytes, entry.schema);
            control::put_u32(bytes, entry.publishers);
        }
        auto encoded = control::put_string(bytes, page->next);
        // Per-record name and page-count bounds guarantee a valid row always fits.
        if (!encoded || bytes.size() > query_page_bytes) {
            return std::unexpected(query_error());
        }
        return bytes;
    }

    vinc::Result<control::Bytes> inspect_topics(const Work& item) {
        control::Reader reader(item.frame.payload);
        const bool exact = item.frame.operation == InspectTopic;
        const auto version = exact ? reader.u32() : query_version;
        const auto after = reader.string();
        if (!reader.done() || version != query_version || (exact && !valid_topic_key(after)) ||
            !within_address_budget(after) || after.find('\0') != std::string::npos) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::InspectTopics});
        }

        TopicDiagnosticsPage page;
        auto iterator = exact ? topics.find(after) : topics.upper_bound(after);
        while (iterator != topics.end() && page.topics.size() < diagnostics_per_page) {
            page.topics.push_back(sample_topic<TopicDiagnostics>(iterator->second));
            ++iterator;
            if (exact) {
                break;
            }
        }

        if (!exact && iterator != topics.end() && !page.topics.empty()) {
            page.next = page.topics.back().name;
        }

        return encode_diagnostics(page);
    }

    vinc::Result<control::Bytes> list_connections(const Work& item) {
        control::Reader reader(item.frame.payload);
        const auto visibility = read_visibility(reader);
        if (!visibility) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopicConnections});
        }

        const auto after = read_cursor(reader, *visibility);
        if (!reader.done() || !valid_cursor(after)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListTopicConnections});
        }

        TopicConnectionsPage page;
        page.next.visibility = *visibility;
        auto remaining = control::max_payload - connection_page_overhead;
        // One worker owns the registry. Stop at the first extra row; a single
        // topic with thousands of subscriptions still fits bounded wire pages.
        auto append = [&](const std::string& topic, std::uint64_t schema, ConnectionRole role,
                          std::uint64_t id, std::uint64_t owner, std::uint64_t epoch) {
            ConnectionCursor key{topic, role, id, *visibility};
            if (!cursor_before(after, key)) {
                return true;
            }
            const auto row_bytes = connection_row_bytes + topic.size();
            if (page.connections.size() == connections_per_page || row_bytes > remaining) {
                page.next = page.connections.back().key;
                return false;
            }

            remaining -= row_bytes;
            page.connections.push_back({std::move(key), schema, owner, epoch});
            return true;
        };
        const auto collect = [&](const Topic& topic) {
            const auto& name = topic.name;
            const bool same_topic = name == after.topic;
            auto publisher = topic.publishers.begin();
            if (same_topic) {
                publisher = after.role == ConnectionRole::Subscriber ? topic.publishers.end() :
                    topic.publishers.upper_bound(after.id);
            }
            for (; publisher != topic.publishers.end(); ++publisher) {
                const auto& registration = publisher->second;
                const auto epoch = registration.diagnostic_epoch();
                if (!append(name, topic.schema, ConnectionRole::Publisher, publisher->first,
                    registration.owner, epoch)) {
                    return false;
                }
            }
            auto subscriber = same_topic && after.role == ConnectionRole::Subscriber ?
                topic.subscribers.upper_bound(after.id) : topic.subscribers.begin();
            for (; subscriber != topic.subscribers.end(); ++subscriber) {
                if (!append(name, topic.schema, ConnectionRole::Subscriber, subscriber->first,
                    subscriber->second.owner, 0)) {
                    return false;
                }
            }
            return true;
        };

        visit_topics(*visibility, after.topic, StartKey::Include, collect);
        return encode_connections(page);
    }

    Result<control::Bytes> check_source(const Work& item) const {
        control::Reader reader(item.frame.payload);
        const auto name = reader.string();
        const auto subscription = reader.u64();
        const auto publisher = reader.u64();
        const auto writer_epoch = subscription ? 0 : reader.u64();
        if (!reader.done() || !valid_subscriber_topic(name) ||
            (!subscription && !writer_epoch) || !publisher) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Receive});
        }

        bool present = false;
        const auto topic = topics.find(resolve_endpoint(item, name, subscription == 0));
        if (topic != topics.end()) {
            if (writer_epoch) {
                const auto source = topic->second.publishers.find(publisher);
                present = source != topic->second.publishers.end() && source->second.owner == item.owner &&
                          source->second.ring && source->second.epoch == writer_epoch;
            } else {
                const auto sub = topic->second.subscribers.find(subscription);
                present = sub != topic->second.subscribers.end() && sub->second.owner == item.owner &&
                          topic->second.publishers.contains(publisher);
            }
        }

        control::Bytes body;
        control::put_u32(body, present ? 1 : 0);
        return body;
    }

    vinc::Result<control::Bytes> execute(const Work& item) {
        switch (item.frame.operation) {
        case ListDemands:
        case ImportSource:
        case ExportSource: {
            const auto operation = static_cast<Operation>(item.frame.operation);
            if (!item.network_service || network_name.empty()) {
                auto action = ErrorOperation::ListTopics;
                if (operation != ListDemands) {
                    action = operation == ImportSource ? ErrorOperation::Advertise : ErrorOperation::Subscribe;
                }
                return std::unexpected(Error{ErrorCode::NetworkAccessDenied, action});
            }
            if (operation == ListDemands) {
                return list_demands(item);
            }

            return operation == ImportSource ? advertise(item) : subscribe(item);
        }
        case ListSubscribers:
            try {
                return list_subscribers(item);
            } catch (const std::bad_alloc&) {
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::SubscribersInfo});
            }
        case QueryTopics:
            return query_topics(item);
        case QueryTopicDiagnostics:
            try {
                return query_topics(item);
            } catch (const std::bad_alloc&) {
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::InspectTopics});
            }
        case InspectTopic:
            return inspect_topics(item);
        case CheckSource:
            return check_source(item);
        case ListTopicConnections:
            try {
                return list_connections(item);
            } catch (const std::bad_alloc&) {
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::ListTopicConnections});
            }
        case InspectTopics:
            return inspect_topics(item);
        case ListTopics:
            return list_topics(item);
        case AdvertiseDedicated:
        case Advertise:
            return advertise(item);
        case SubscribeLoaned:
        case Subscribe:
        case SubscribeRemote:
            return subscribe(item);
        case PrepareNotificationFlag:
            try {
                return prepare_notification_flag(item);
            } catch (const std::bad_alloc&) {
                return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::PrepareNotificationFlag});
            }
        case EnableNotifications:
            return enable_notifications(item);
        case ClosePublisher:
        case Unsubscribe:
            return close_registration(item);
        case ReleaseBatch:
            return release_batch(item);
        default:
            return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::Receive));
        }
    }

    // No Session is created for a central read. The queued closure owns both the
    // query and its completion, even if the caller times out before dispatch.
    template<class T, class Read>
    Result<T> read_until(Deadline deadline, ErrorOperation operation, Read read) {
        const Error timeout{ErrorCode::Timeout, operation};
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::unexpected(timeout);
        }

        try {
            auto completion = std::make_shared<std::promise<Result<T>>>();
            auto result = completion->get_future();
            Work item;
            item.read_registry = [this, completion, deadline, operation, read = std::move(read)] {
                if (std::chrono::steady_clock::now() >= deadline) {
                    completion->set_value(std::unexpected(Error{ErrorCode::Timeout, operation}));
                    return;
                }
                try {
                    completion->set_value(read(std::as_const(*this)));
                } catch (const std::bad_alloc&) {
                    completion->set_value(std::unexpected(Error{ErrorCode::ResourceExhausted, operation}));
                } catch (...) {
                    completion->set_value(std::unexpected(Error{ErrorCode::WorkerFailed, operation}));
                }
            };
            {
                std::lock_guard lock(mutex);
                if (stopping) {
                    return std::unexpected(Error{ErrorCode::Closed, operation});
                }
                if (work.size() >= config::message_bus_manager_queue_size) {
                    return std::unexpected(Error{ErrorCode::CapacityExceeded, operation});
                }
                work.push_back(std::move(item));
                ++pending_work;
                cv.notify_all();
            }

            if (result.wait_until(deadline) != std::future_status::ready) {
                return std::unexpected(timeout);
            }
            return result.get();
        } catch (const std::bad_alloc&) {
            return std::unexpected(Error{ErrorCode::ResourceExhausted, operation});
        } catch (const std::future_error&) {
            return std::unexpected(Error{ErrorCode::WorkerFailed, operation});
        }
    }

    // Serialize registration and cleanup work outside the ModuleManager supervisor.
    // pending_work includes the active item, allowing shutdown to wait for cleanup completion.
    void run() {
        for (;;) {
            Work item;
            {
                std::unique_lock lock(mutex);
                const auto has_work = [&] { return stopping || !work.empty(); };
                if (retry_at == Deadline::max()) {
                    cv.wait(lock, has_work);
                } else {
                    cv.wait_until(lock, retry_at, has_work);
                }
                if (work.empty()) {
#ifdef VINC_MESSAGE_BUS_TESTING
                    testing::topology_worker_wake();
#endif
                    if (stopping) {
                        break;
                    }
                    lock.unlock();
                    flush_pages();
                    continue;
                }
                item = std::move(work.front());
#ifdef VINC_MESSAGE_BUS_TESTING
                testing::topology_worker_wake();
#endif
                work.pop_front();
                if (item.frame.operation == SyncAck) {
                    queued_receipts.erase(item.owner);
                }
            }

            struct Completed {
                Impl& self;

                ~Completed() {
                    std::lock_guard lock(self.mutex);
                    --self.pending_work;
                    self.cv.notify_all();
                }
            } completed{*this};

            try {
                if (item.read_registry) {
                    item.read_registry();
                    flush_pages();
                    continue;
                }
                if (item.exit) {
                    exited(item.owner);
                    flush_pages();
                    continue;
                }

                if (item.frame.operation == SyncAck && !peers.contains(item.owner)) {
                    continue;
                }
                auto [peer, added] = peers.try_emplace(item.owner, item.session, item.notification_name,
                                                        item.owner, item.name);
                if (added) {
                    peer->second.network_service = item.network_service;
                }
                if (peer->second.session != item.session || item.frame.domain != message_bus_domain ||
                    peer->second.network_service != item.network_service) {
                    item.session->close();
                    continue;
                }

                if (item.frame.kind == control::Kind::Request) {
                    if (!item.frame.request || item.frame.request <= peer->second.last_request) {
                        item.session->close();
                        continue;
                    }

                    peer->second.last_request = item.frame.request;
                    response(item, execute(item));
                } else if (item.frame.kind == control::Kind::Event && !item.frame.request && item.frame.operation == SyncAck) {
                    receipt(item.owner, peer->second, item.frame);
                } else if (item.frame.kind == control::Kind::Event && !item.frame.request &&
                           (item.frame.operation == ClosePublisher || item.frame.operation == Unsubscribe)) {
                    if (!execute(item)) {
                        item.session->close();
                    }
                } else {
                    item.session->close();
                }

                // A bounded diagnostic read cannot leave an empty registration.
                const auto operation = item.frame.operation;
                if (!browsing_operation(operation) && operation != ReleaseBatch &&
                    operation != CheckSource && operation != SyncAck && operation != PrepareNotificationFlag) {
                    prune();
                }
                flush_pages();
            } catch (...) {
                if (item.session) {
                    item.session->close();
                }
            }
        }

        in_use_topics.clear();
        subscribed_topics.clear();
        topics.clear();
        peers.clear();
    }
};

BusManager::BusManager(std::unique_ptr<Impl> implementation) noexcept : impl_(std::move(implementation)) {
}

vinc::Result<std::unique_ptr<BusManager>> BusManager::create(Limits settings,
    std::shared_ptr<vinc::detail::ResourceNames> resources, PublisherDefaultsSource defaults,
    TopicLimitSource topic_limit, SharedBudgetSource shared_budget) {
    if (!settings.publishers_per_topic ||
        settings.publishers_per_topic > maximum_attached_publishers || !settings.subscribers_per_topic ||
        settings.subscribers_per_topic > maximum_ring_buffer_readers) {
        return std::unexpected(vinc::Error{ErrorCode::InvalidArgument, ErrorOperation::Create});
    }

    try {
        auto impl = std::make_unique<Impl>(settings, std::move(resources), std::move(defaults),
            std::move(topic_limit), std::move(shared_budget));
        auto result = std::unique_ptr<BusManager>(new BusManager(std::move(impl)));
        result->impl_->start_worker();
        return result;
    } catch (const std::system_error& failure) {
        return std::unexpected(vinc::Error{ErrorCode::WorkerFailed, ErrorOperation::StartWorker,
                                           osal::native_error(failure.code())});
    } catch (const std::bad_alloc&) {
        return std::unexpected(vinc::Error{ErrorCode::ResourceExhausted, ErrorOperation::Create});
    }
}

BusManager::~BusManager() = default;

Result<TopicPage> BusManager::query_topics(TopicQuery query, Deadline deadline, TopicMatch match) {
    if (!within_address_budget(query.search) || query.search.contains('\0') ||
        (match == TopicMatch::Prefix && query.search.empty())) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ListTopics});
    }
    if (!valid_query(query)) {
        return std::unexpected(query_error());
    }

    return impl_->read_until<TopicPage>(deadline, ErrorOperation::ListTopics,
        [query = std::move(query), match](const Impl& registry) {
            return registry.scan_topics<TopicPage>(query, match);
        });
}

Result<std::optional<TopicDescription>> BusManager::describe_topic(
    std::string name, std::string cursor, Deadline deadline) {
    if (!valid_topic_key(name)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
    }
    if (cursor.size() > query_cursor_bytes) {
        return std::unexpected(summary_error());
    }

    return impl_->read_until<std::optional<TopicDescription>>(deadline, ErrorOperation::InspectTopics,
        [query = TopicQuery{std::move(name), 0, std::move(cursor)}](const Impl& registry) {
            return registry.describe_topic(query);
        });
}

Result<std::optional<TopicDiagnostics>> BusManager::inspect_topic(std::string name, Deadline deadline) {
    if (!valid_topic_key(name)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
    }

    return impl_->read_until<std::optional<TopicDiagnostics>>(deadline, ErrorOperation::InspectTopics,
        [name = std::move(name)](const Impl& registry) -> std::optional<TopicDiagnostics> {
            const auto found = registry.topics.find(name);
            if (found == registry.topics.end()) {
                return std::nullopt;
            }
            return Impl::sample_topic<TopicDiagnostics>(found->second);
        });
}

std::optional<RegistrationCleanupFailure> BusManager::last_registration_cleanup_failure() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->last_cleanup;
}

std::optional<TopologyStatus> BusManager::topology_status(std::uint64_t owner) const {
    std::lock_guard lock(impl_->mutex);
    const auto found = impl_->status.find(owner);
    if (found == impl_->status.end()) {
        return std::nullopt;
    }
    return found->second;
}

Result<void> BusManager::configure_network(std::string local_name) {
    std::lock_guard lock(impl_->mutex);
    if (impl_->submitted || !impl_->network_name.empty() || !vinc::detail::valid_instance_name(local_name)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Create});
    }

    impl_->network_name = std::move(local_name);
    return {};
}

vinc::Result<void> BusManager::submit(std::uint64_t owner, std::string name,
                                      std::shared_ptr<control::Session> session, control::Frame frame, std::string notification_name,
                                      bool network_service) {
    // Reject old/unknown versions before queueing any registration or release work.
    if (frame.domain != message_bus_domain || !supported_operation(frame.operation)) {
        return std::unexpected(vinc::Error{ErrorCode::Protocol, ErrorOperation::Submit});
    }

    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) {
        return std::unexpected(vinc::Error{ErrorCode::Closed, ErrorOperation::Submit});
    }
    if (frame.operation == SyncAck) {
        auto ack = decode_topology_ack(frame.payload);
        if (frame.kind != control::Kind::Event || frame.request || !ack) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Submit});
        }
        if (ack->id.generation != owner) {
            return {};
        }
        auto [slot, inserted] = impl_->queued_receipts.try_emplace(owner, *ack);
        if (!inserted) {
            if (slot->second.id == ack->id && slot->second.receipt == ack->receipt) {
                return {};
            }
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Submit});
        }
    } else if (impl_->work.size() >= config::message_bus_manager_queue_size) {
        return std::unexpected(vinc::Error{ErrorCode::CapacityExceeded, ErrorOperation::Submit});
    }

    impl_->work.push_back({owner, std::move(name), std::move(session), std::move(frame), false,
                           std::move(notification_name), network_service});
    impl_->submitted = true;
    ++impl_->pending_work;
    impl_->cv.notify_all();
    return {};
}

void BusManager::exited(std::uint64_t owner) {
    std::lock_guard lock(impl_->mutex);
    // Cleanup is never discarded due to the application request queue limit.
    impl_->work.push_back({owner, {}, {}, {}, true});
    ++impl_->pending_work;
    impl_->cv.notify_all();
}

vinc::Result<void> BusManager::drain_until(vinc::Deadline deadline) {
    std::unique_lock lock(impl_->mutex);
    if (!impl_->cv.wait_until(lock, deadline, [&] {
            return impl_->pending_work == 0;
        })) {
        return std::unexpected(vinc::Error{ErrorCode::Timeout, ErrorOperation::Drain});
    }
    return {};
}
}
