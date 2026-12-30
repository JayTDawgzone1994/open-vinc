#include <vinc/control/channel.hpp>
#include <vinc/message/detail/framework_access.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/message_bus/detail/dispatch.hpp>
#include <vinc/message_bus/detail/query_protocol.hpp>
#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <vinc/message_bus/detail/topology_protocol.hpp>
#include <vinc_messages/Frame.hpp>
#include <vinc_messages/Point.hpp>
#include <atomic>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
namespace bus = vinc::message_bus;
namespace mb = vinc::message_bus::detail;
constexpr auto budget = 5s;
constexpr auto dispatch_tick = 1ms;
constexpr bus::PublisherOptions eager{2, 1024};
constexpr bus::PublisherOptions lazy{2, 1024, bus::Allocation::Lazy};

Deadline deadline() {
    return control::Clock::now() + budget;
}

void require(bool condition, const char* reason) {
    if (!condition) {
        throw std::runtime_error(reason);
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

template<class T> void rejected(const Result<T>& result, bus::ErrorCode code) {
    require(!result, "unexpected success");
    if (!result.error().is(code)) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}

// The two session ends use the real codecs, queues and registry. Only the
// supervisor's binding of a trusted MID/name to this connection is simulated.
class Peer {
    mb::BusManager& manager_;
    std::uint64_t mid_;
    std::string name_;
    std::unique_ptr<control::Service> service_;
    std::shared_ptr<control::Session> central_;
    std::shared_ptr<control::Session> module_;
    std::shared_ptr<bus::Client> client_;
    std::function<void(control::Frame&)> before_receive_;
    std::jthread dispatch_;

    void pump(std::stop_token stop) {
        while (!stop.stop_requested()) {
            take(mb::RuntimeAccess::progress_control(*client_));
            auto request = take(central_->try_receive());
            if (request) {
                take(manager_.submit(mid_, name_, central_, std::move(*request)));
            }

            auto reply = take(module_->try_receive());
            if (reply) {
                if (before_receive_) {
                    before_receive_(*reply);
                }
                take(mb::RuntimeAccess::receive(*client_, std::move(*reply)));
            } else if (!request) {
                std::this_thread::sleep_for(dispatch_tick);
            }
        }
    }

public:
    Peer(mb::BusManager& manager, std::uint64_t mid, std::string name,
         std::function<void(control::Frame&)> before_receive = {})
        : manager_(manager), mid_(mid), name_(std::move(name)), before_receive_(std::move(before_receive)) {
        service_ = take(control::Service::create(2));
        auto listener = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream));
        take(listener.bind(osal::IpEndpoint{osal::IPv4Address::loopback(), 0}));
        take(listener.listen(1));
        auto socket = take(osal::Socket::open(osal::AddressFamily::IPv4, osal::SocketType::Stream));
        take(socket.connect_until(take(listener.local_address()), deadline()));
        auto incoming = take(listener.accept_until(deadline()));
        control::Options options;
        options.role = control::Role::Central;
        options.generation = mid;
        options.token = "dedicated-test";
        central_ = take(service_->attach(std::move(incoming), options));
        options.role = control::Role::Module;
        module_ = take(service_->attach(std::move(socket), options));
        take(central_->wait_open(deadline()));
        take(module_->wait_open(deadline()));
        client_ = take(mb::RuntimeAccess::create(module_, mid));
        dispatch_ = std::jthread([this](std::stop_token stop) {
            try {
                pump(stop);
            } catch (const std::exception& error) {
                std::cerr << name_ << " control failure: " << error.what() << std::endl;
                module_->close();
            }
        });
    }

    ~Peer() {
        dispatch_.request_stop();
        dispatch_.join();
        mb::RuntimeAccess::shutdown(*client_);
        manager_.exited(mid_);
    }

    bus::Client* operator->() {
        return client_.get();
    }

    bus::Client& operator*() {
        return *client_;
    }
};

void isolation(Peer& camera, Peer& viewer) {
    constexpr auto invalid = bus::ErrorCode::InvalidArgument;
    for (const char* address : {"!", "!/image", "!camera/", "!camera", "!a.b/image", "!a b/image",
             "!camera/!peer/image", "!camera/@peer/image", "!/camera/viewer/image"}) {
        rejected(camera->advertise<Frame>(address, eager), invalid);
        rejected(viewer->subscribe_loaned<Frame>(address), invalid);
    }
    rejected(viewer->subscribe<Frame>("!camera/image"), invalid);
    rejected(viewer->subscribe<Frame>("@remote/!camera/image"), invalid);
    rejected(viewer->subscribe_loaned<Frame>("image"), invalid);
    rejected(viewer->subscribe_loaned<Frame>("@remote/image"), invalid);
    auto& service = *viewer;
    const auto hash = Frame::schema().hash;
    rejected(mb::ImageAccess::subscribe(service, "!camera/image", hash), invalid);
    rejected(mb::ImageAccess::subscribe(service, "!/camera/viewer/image", hash), invalid);
    rejected(mb::ImageAccess::subscribe_export(service, "!camera/image", hash), invalid);
    rejected(mb::ImageAccess::advertise_import(service, "@remote/!camera/image", hash, "camera", 1), invalid);
    require(take(camera->list_topics()).topics.empty(), "invalid registration created a Topic");
}

void matched(const bus::LoanedSubscriber<Frame>& subscriber, std::uint64_t owner, std::uint64_t floor,
             std::uint64_t retired_id = 0) {
    const auto until = deadline();
    const auto core = mb::DispatchAccess::core(subscriber);
    for (;;) {
        const auto sources = mb::inspect_sources(core);
        // The writer's close ACK does not acknowledge dispatch of the reader's
        // topology page. Only the replacement has a new starting floor.
        if (!sources.empty() && sources.front().descriptor.id != retired_id) {
            const auto& source = sources.front();
            require(sources.size() == 1 && source.descriptor.owner == owner, "wrong sender");
            require(source.descriptor.readers == 1 && source.reader == 0, "more than one reader slot");
            if (source.floor != floor) {
                throw std::runtime_error("unexpected NewOnly floor for MID " + std::to_string(owner) +
                    " publisher " + std::to_string(source.descriptor.id) + " expected " +
                    std::to_string(floor) + " got " + std::to_string(source.floor));
            }
            return;
        }

        require(control::Clock::now() < until, "dedicated Attach not delivered");
        std::this_thread::sleep_for(dispatch_tick);
    }
}

void pairing(mb::BusManager& manager) {
    Peer camera(manager, 1, "camera");
    Peer viewer(manager, 2, "viewer");
    Peer other(manager, 3, "other");
    isolation(camera, viewer);

    constexpr auto duplicate = bus::ErrorCode::EndpointAlreadyRegistered;
    auto writer = take(camera->advertise<Frame>("!viewer/camera/image", eager));
    auto ordinary = take(camera->advertise<Frame>("camera/image", eager));
    auto wrong = take(other->subscribe_loaned<Frame>("!camera/camera/image"));
    require(mb::inspect_sources(mb::DispatchAccess::core(wrong)).empty(), "third party matched");
    auto sample = make_message<Frame>();
    require(take(writer.push(*sample)) == bus::PublishStatus::Published, "eager push");
    rejected(camera->advertise<Frame>("!viewer/camera/image", eager), duplicate);
    rejected(viewer->subscribe_loaned<Point>("!camera/camera/image"), bus::ErrorCode::TypeMismatch);
    auto reader = take(viewer->subscribe_loaned<Frame>("!camera/camera/image"));
    matched(reader, 1, 1);
    rejected(viewer->subscribe_loaned<Frame>("!camera/camera/image"), duplicate);
    const auto info = take(camera->subscribers_info("!viewer/camera/image"));
    require(info.size() == 1 && info.front().mid == 2 && info.front().module_name == "viewer", "wrong receiver");
    require(take(camera->subscribers_info("camera/image")).empty(), "ordinary subscriber count polluted");

    auto reverse = take(camera->subscribe_loaned<Frame>("!viewer/camera/image"));
    auto response = take(viewer->advertise<Frame>("!camera/camera/image", eager));
    matched(reverse, 2, 0);
    auto second = take(other->advertise<Frame>("!viewer/camera/image", lazy));
    rejected(other->advertise<Point>("!viewer/camera/image", lazy), duplicate);
    require(take(second.push(*sample)) == bus::PublishStatus::NoSubscribers, "unmatched Lazy writer activated");
    auto second_reader = take(viewer->subscribe_loaned<Frame>("!other/camera/image"));
    matched(second_reader, 3, 0);
    matched(reader, 1, 1);

    // Neither the unpaired third reader nor the ordinary publication can
    // complete a pair by sharing the suffix of a directional key.
    bus::ConnectionCursor paired;
    paired.visibility = bus::TopicVisibility::InUse;
    const auto graph = take(viewer->list_topic_connections(paired, deadline()));
    std::set<std::string> lanes;
    for (const auto& endpoint : graph.connections) {
        lanes.insert(endpoint.key.topic);
    }
    require(graph.next.topic.empty() && graph.connections.size() == 6 &&
            lanes == std::set<std::string>{mb::dedicated_key("camera", "viewer", "camera/image"),
                                           mb::dedicated_key("viewer", "camera", "camera/image"),
                                           mb::dedicated_key("other", "viewer", "camera/image")},
            "InUse did not preserve the exact directed lanes");

    take(reader.close());
    take(writer.close());
    auto changed = take(camera->advertise<Point>("!viewer/camera/image", lazy));
    take(changed.close());
    take(ordinary.close());
    take(wrong.close());
    take(reverse.close());
    take(response.close());
    take(second_reader.close());
    take(second.close());
    require(take(camera->inspect_topics()).topics.empty(), "registrations survived confirmed close");
}

void failed_validation_releases_reader(const std::shared_ptr<mb::SubscriberCore>& core,
                                       const mb::ReadBatch& batch) {
    const auto sources = mb::inspect_sources(core);
    require(sources.size() == 1, "missing dedicated source");
    const auto& source = sources.front();
    auto ring = take(mb::RingBuffer::open(source.descriptor, false));
    const auto invalid = mb::read_loan_batch(core, batch, Point::schema());
    rejected(invalid, bus::ErrorCode::TypeMismatch);
    const Error cause{message::ErrorCode::TypeMismatch, message::ErrorOperation::ValidateImage};
    const auto causes = invalid.error().causes();
    require(invalid.error().is_operation(bus::ErrorOperation::Next) &&
            causes.size() == 1 && causes.front() == cause.record(), "lost read validation cause");

    // Retrying would overwrite this same reader token and hide a leaked pin.
    require(mb::shared_load(ring->reader(source.reader).token) == 0, "rejected image retained the reader");
}

void lease_lifetime(mb::BusManager& manager) {
    using Access = message::detail::FrameworkAccess;
    Peer camera(manager, 6, "front");
    Peer viewer(manager, 7, "screen");
    constexpr bus::PublisherOptions options{2, 8192, bus::Allocation::Eager, 0ms};
    auto writer = take(camera->advertise<Frame>("!screen/video", options));
    auto sample = make_message<Frame>();
    sample->data().sequence = 1;
    take(writer.push(*sample));
    auto pending = take(writer.get_next());
    (*pending).data().sequence = 2;
    auto reader = take(viewer->subscribe_loaned<Frame>("!front/video"));
    take(writer.commit(pending));
    sample->data().sequence = 3;
    take(writer.push(*sample));
    matched(reader, 6, 1);

    const auto core = mb::DispatchAccess::core(reader);
    const auto batch = take(mb::capture(core));
    failed_validation_releases_reader(core, batch);
    auto lease = take(mb::read_loan_batch(core, batch, Frame::schema()));
    const auto candidate = lease->ring->candidate(1, false);
    require(candidate && candidate->sequence == 2 && Access::reads_from(lease->access,
            lease->ring->payload(*candidate)), "read did not borrow the mapped publication");
    const auto escaped = lease->access;
    std::unique_ptr<Frame> retained;
    {
        const auto loan = mb::DispatchAccess::loan<Frame>(*lease);
        require(loan.data().sequence.get() == 2 && loan.topic_name() == "!front/video" &&
                loan.publisher_name() == "front", "wrong first delivery");

        // Fail construction after the storage clone, without affecting the control threads.
        const auto failed = mb::copy_read_loan(*lease, message::detail::record_type<Frame>(),
            [](message::detail::Binding) -> std::unique_ptr<BaseMessage> {
                throw std::bad_alloc{};
            });
        rejected(failed, bus::ErrorCode::ResourceExhausted);
        require(failed.error().is_operation(bus::ErrorOperation::Next), "wrong copy failure operation");
        require(take(writer.push(*sample)) == bus::PublishStatus::ReaderTimeout, "failed copy released the reader");
        require(loan.data().sequence.get() == 2, "failed copy invalidated the loan");
        retained = take(loan.copy());
        require(retained->get_topic_count() == loan.get_topic_count(), "copy retry lost delivery metadata");
    }
    rejected(mb::read_loan_batch(core, batch, Frame::schema()), bus::ErrorCode::OperationInProgress);
    auto close = std::async(std::launch::async, [&reader] { return reader.close(); });
    require(close.wait_until(deadline()) == std::future_status::ready, "close blocked during callback");
    rejected(close.get(), bus::ErrorCode::OperationInProgress);
    require(take(writer.push(*sample)) == bus::PublishStatus::ReaderTimeout, "live reader overwritten");
    lease.reset();
    require(!Access::readable(escaped), "copied proxy prolonged access");
    sample->data().sequence = 99;
    require(take(writer.push(*sample)) == bus::PublishStatus::Published, "released reader still blocked the writer");
    require(retained->data().sequence.get() == 2, "copy retry aliased the reused slot");
    auto last = take(mb::read_loan_batch(core, batch, Frame::schema()));
    require(mb::DispatchAccess::loan<Frame>(*last).data().sequence.get() == 3, "wrong next publication");
    take(writer.close());
    auto replacement = take(camera->advertise<Frame>("!screen/video", options));
    sample->data().sequence = 4;
    take(replacement.push(*sample));
    require(mb::DispatchAccess::loan<Frame>(*last).data().sequence.get() == 3, "old mapping invalidated");
    const auto retired_id = last->instance;
    last.reset();
    matched(reader, 6, 0, retired_id);
    auto next = take(mb::read_loan_batch(core, take(mb::capture(core)), Frame::schema()));
    require(next->instance != retired_id && mb::DispatchAccess::loan<Frame>(*next).data().sequence.get() == 4,
            "new generation skipped");
    next.reset();
    take(reader.close());
    take(replacement.close());
}

// The losing call has to reach the same authoritative registry. Registering
// just the reader first also exercises the no-publisher side of NewOnly.
template<class Register> auto single_winner(Register register_role) {
    std::promise<void> start;
    auto gate = start.get_future().share();
    auto compete = [&] {
        require(gate.wait_until(deadline()) == std::future_status::ready, "registration gate timeout");
        return register_role();
    };
    auto other = std::async(std::launch::async, compete);
    start.set_value();
    auto first = compete();
    auto second = other.get();
    require(first.has_value() != second.has_value(), "concurrent registration must have one winner");
    if (first) {
        rejected(second, bus::ErrorCode::EndpointAlreadyRegistered);
        return std::move(*first);
    }

    rejected(first, bus::ErrorCode::EndpointAlreadyRegistered);
    return std::move(*second);
}

void admission(mb::BusManager& manager) {
    Peer source(manager, 8, "source");
    Peer target(manager, 9, "target");
    auto reader = single_winner([&] {
        return target->subscribe_loaned<Frame>("!source/video");
    });
    auto writer = single_winner([&] {
        return source->advertise<Frame>("!target/video", lazy);
    });
    matched(reader, 8, 0);
    auto pending = take(writer.get_next());
    require(pending.available(), "matching reader did not activate Lazy");
    take(reader.close());
    rejected(writer.commit(pending), bus::ErrorCode::InvalidLoan);
    auto replacement = take(target->subscribe_loaned<Frame>("!source/video"));
    matched(replacement, 8, 0);
    const auto until = deadline();
    auto message = make_message<Frame>();
    while (take(writer.push(*message)) != bus::PublishStatus::Published) {
        require(control::Clock::now() < until, "stale loan blocked Lazy handoff");
        std::this_thread::sleep_for(dispatch_tick);
    }
    const auto core = mb::DispatchAccess::core(replacement);
    auto delivery = take(mb::read_loan_batch(core, take(mb::capture(core)), Frame::schema()));
    require(delivery->publisher == "source", "new Lazy generation did not deliver");
    delivery.reset();
    take(replacement.close());
    take(writer.close());
}

void reader_restart(mb::BusManager& manager) {
    constexpr std::uint64_t camera_mid = 10;
    constexpr bus::PublisherOptions options{4, 8192};
    Peer camera(manager, camera_mid, "source");
    auto writer = take(camera->advertise<Frame>("!target/video", options));
    const auto epoch = [&](std::uint64_t reader_mid, std::uint32_t floor) {
        auto sample = make_message<Frame>();
        sample->data().sequence = floor;
        require(take(writer.push(*sample)) == bus::PublishStatus::Published, "missing pre-pairing publication");
        auto pending = take(writer.get_next());
        (*pending).data().sequence = floor + 1;

        std::atomic<bool> delayed{false};
        std::atomic<bool> repaired{false};
        bool inject_gap = true;
        Peer viewer(manager, reader_mid, "target", [&](control::Frame& frame) {
            if (frame.operation == mb::SubscribeLoaned) {
                // The registry has paired us, but the client cannot see its reply
                // until both B (borrowed before pairing) and C are committed.
                take(writer.commit(pending));
                auto next = take(writer.get_next());
                (*next).data().sequence = floor + 2;
                take(writer.commit(next));
                delayed.store(true);
            } else if (frame.operation == mb::SyncPage) {
                auto page = take(mb::decode_topology_page(frame.payload));
                if (inject_gap && page.mode == mb::TopologyMode::Delta) {
                    // A valid delta with a missing predecessor forces the real
                    // Client to ask the registry for a fresh snapshot.
                    inject_gap = false;
                    ++page.base;
                    ++page.target;
                    frame.payload = take(mb::encode_topology_page(page));
                } else if (!inject_gap && page.mode == mb::TopologyMode::Snapshot && page.final) {
                    repaired.store(true);
                }
            }
        });

        auto reader = take(viewer->subscribe_loaned<Frame>("!source/video"));
        require(delayed.load(), "late subscription response not exercised");
        matched(reader, camera_mid, floor);
        auto trigger = take(viewer->subscribe<Frame>("repair"));
        auto signal = take(camera->advertise<Frame>("repair", eager));
        const auto until = deadline();
        for (;;) {
            const auto status = manager.topology_status(reader_mid);
            if (repaired.load() && status && status->target && status->applied == status->target) {
                break;
            }
            require(control::Clock::now() < until, "snapshot not acknowledged");
            std::this_thread::sleep_for(dispatch_tick);
        }

        matched(reader, camera_mid, floor);
        const auto core = mb::DispatchAccess::core(reader);
        const auto batch = take(mb::capture(core));
        for (const auto sequence : {floor + 1, floor + 2}) {
            auto lease = take(mb::read_loan_batch(core, batch, Frame::schema()));
            const auto loan = mb::DispatchAccess::loan<Frame>(*lease);
            require(loan.data().sequence.get() == sequence && loan.get_topic_count() == sequence,
                    "snapshot replayed A or skipped B/C");
        }
        rejected(mb::read_loan_batch(core, batch, Frame::schema()), bus::ErrorCode::NoNewData);
        require(reader.stats().lost_messages == 0, "NewOnly reported pre-pairing history as a gap");
        take(trigger.close());
        take(signal.close());
        take(reader.close());
    };

    epoch(11, 1);
    epoch(12, 4);
    take(writer.close());
}

void shared_budget() {
    constexpr std::uint32_t slots = 2;
    constexpr std::uint64_t capacity = 8192;
    const auto exact = sizeof(mb::SharedWord) + mb::RingBuffer::control_bytes(slots, 1) +
                       slots * mb::RingBuffer::slot_stride(capacity);
    std::atomic<std::uint64_t> limit{exact - 1};
    auto manager = take(mb::BusManager::create({}, {}, {}, {}, [&]() -> Result<std::uint64_t> {
        return limit.load();
    }));
    Peer camera(*manager, 13, "camera");
    Peer viewer(*manager, 14, "viewer");
    constexpr bus::PublisherOptions options{slots, capacity};
    constexpr auto denied = bus::ErrorCode::ResourceExhausted;

    // With no existing endpoint, admission must release both the Topic and counter.
    rejected(camera->advertise<Frame>("!viewer/image", options), denied);
    require(take(camera->list_topics()).topics.empty(), "quota left a dedicated Topic");
    auto reader = take(viewer->subscribe_loaned<Frame>("!camera/image"));
    rejected(camera->advertise<Frame>("!viewer/image", options), denied);
    require(mb::inspect_sources(mb::DispatchAccess::core(reader)).empty(), "failed Publisher attached");
    limit.store(exact);
    auto writer = take(camera->advertise<Frame>("!viewer/image", options));
    matched(reader, 13, 0);
    take(reader.close());
    take(writer.close());

    // Reverse the order. Failed Lazy activation must preserve the Publisher
    // without retaining a reader slot, demand or an extra shared-memory charge.
    limit.store(exact - 1);
    auto idle = take(camera->advertise<Frame>("!viewer/image", {slots, capacity, bus::Allocation::Lazy}));
    rejected(viewer->subscribe_loaned<Frame>("!camera/image"), denied);
    require(take(camera->subscribers_info("!viewer/image")).empty(), "failed Lazy reader retained demand");
    auto sample = make_message<Frame>();
    require(take(idle.push(*sample)) == bus::PublishStatus::NoSubscribers && idle.stats().shared_bytes == 0,
            "unfunded activation retained a ring");
    limit.store(exact);
    auto retry = take(viewer->subscribe_loaned<Frame>("!camera/image"));
    matched(retry, 13, 0);
    take(retry.close());
    take(idle.close());
    auto rebuilt = take(camera->advertise<Frame>("!viewer/image", options));
    take(rebuilt.close());
    require(take(camera->list_topics()).topics.empty(), "closing the funded pair did not release its Topic");
}

void pages(mb::BusManager& manager) {
    const std::string source(mb::maximum_peer_name_bytes, 'A');
    const std::string target(mb::maximum_peer_name_bytes, 'B');
    const std::string topic(mb::maximum_name_bytes, 'a');
    const auto key = mb::dedicated_key(source, target, topic);
    require(key.size() == mb::maximum_dedicated_key_bytes && mb::valid_topic_key(key), "maximum key");
    require(!mb::valid_topic_key(key + "a"), "oversized key");
    require(!mb::valid_dedicated_address("!" + source + "A/name"), "oversized peer");
    bus::TopicQuery query{key, Frame::schema().hash, {}};
    query.cursor = take(mb::query_cursor(query, std::string(mb::maximum_name_bytes, 'g'), key));
    require(query.cursor.size() == mb::query_cursor_bytes && take(mb::query_position(query)).after == key,
            "maximum query cursor");

    Peer writer(manager, 4, source);
    Peer viewer(manager, 5, target);
    std::vector<bus::Publisher<Frame>> publishers;
    std::set<std::string> expected;
    for (std::size_t index = 0; index < mb::topics_per_page + 1; ++index) {
        auto name = topic;
        const auto suffix = std::to_string(index);
        name.replace(name.size() - suffix.size(), suffix.size(), suffix);
        expected.insert(mb::dedicated_key(source, target, name));
        publishers.push_back(take(writer->advertise<Frame>("!" + target + "/" + name, lazy)));
    }

    std::set<std::string> seen;
    auto page = take(viewer->list_topics());
    require(!page.next.empty() && page.topics.size() < mb::topics_per_page, "directory exceeded byte budget");
    for (;;) {
        for (const auto& row : page.topics) {
            require(seen.insert(row.name).second, "duplicate directory entry");
        }
        if (page.next.empty()) {
            break;
        }
        page = take(viewer->list_topics(page.next));
    }
    require(seen == expected, "directory skipped keys");

    seen.clear();
    bus::ConnectionCursor cursor;
    do {
        auto graph = take(viewer->list_topic_connections(cursor, deadline()));
        for (const auto& row : graph.connections) {
            require(seen.insert(row.key.topic).second, "duplicate connection");
        }
        cursor = std::move(graph.next);
    } while (!cursor.topic.empty());
    require(seen == expected, "graph skipped keys");

    seen.clear();
    query = {key.substr(0, key.size() - 2), Frame::schema().hash, {}};
    do {
        auto summary = take(viewer->query_topic_diagnostics(query, deadline()));
        for (const auto& row : summary.topics) {
            require(seen.insert(row.name).second, "duplicate summary");
        }
        query.cursor = std::move(summary.next);
    } while (!query.cursor.empty());
    require(seen == expected, "summary skipped keys");
    const auto first = take(viewer->inspect_topic(*expected.begin(), deadline()));
    require(first && first->name == *expected.begin(), "inspection failed");
    for (auto& publisher : publishers) {
        take(publisher.close());
    }
}
}

int main() {
    try {
        auto manager = take(mb::BusManager::create());
        take(manager->configure_network("home"));
        pairing(*manager);
        take(manager->drain_until(deadline()));
        lease_lifetime(*manager);
        take(manager->drain_until(deadline()));
        admission(*manager);
        take(manager->drain_until(deadline()));
        reader_restart(*manager);
        take(manager->drain_until(deadline()));
        shared_budget();
        pages(*manager);
        take(manager->drain_until(deadline()));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
