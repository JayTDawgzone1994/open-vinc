#include "exchange.hpp"
#include <vinc/osal/shared_atomic.hpp>

namespace vinc::network {
using wire::Kind;

bool Link::control_frame(wire::Bytes bytes) {
    if (control.size() >= config::network_control_frames || bytes.size() > max_frame_bytes) {
        // A lost control record would desynchronize the two endpoint tables.
        // A new handshake always rebuilds them from the live subscriptions.
        failed = true;
        return false;
    }

    control.push_back(std::move(bytes));
    return true;
}

void Link::sent() {
    if (completion) {
        completion->local.record(false);
        completion->dirty = true;
        completion.reset();
    }
}

bool PayloadBudget::reserve(Link& link, std::size_t bytes) {
    if (bytes > config::network_peer_bytes - link.held ||
        bytes > config::network_service_bytes - retained_) {
        return false;
    }

    link.held += bytes;
    retained_ += bytes;
    return true;
}

void PayloadBudget::release(Link& link, std::size_t bytes) {
    link.held -= bytes;
    retained_ -= bytes;
}

void Exchange::scan(Deadline now) {
    auto page = message_bus::detail::ImageAccess::demands(client_, after_,
        now + config::network_refresh_interval);
    if (!page) {
        failure = error_to_string(page.error());
        scanning_.clear();
        after_.clear();
        next_scan_ = now + config::network_refresh_interval;
        return;
    }

    for (auto& demand : page->topics) {
        auto key = demand.name;
        scanning_.insert_or_assign(std::move(key), std::move(demand));
    }
    after_ = std::move(page->next);
    if (!after_.empty()) {
        return;
    }

    // A partial page or failed scan must not cancel an unrelated Topic.
    demands.swap(scanning_);
    scanning_.clear();
    next_scan_ = now + config::network_refresh_interval;
    for (auto& [id, link] : links) {
        if (link.peer.vid) {
            reconcile(link);
        }
    }
}

void Exchange::maintain(Deadline now) {
    if (now >= next_scan_) {
        scan(now);
    }
    for (auto& [connection, link] : links) {
        if (link.list_pending && now >= link.list_until) {
            link.failed = true;
        }
        for (const auto& [id, deadline] : link.cancelling) {
            if (now >= deadline) {
                link.failed = true;
                break;
            }
        }
    }
}

void Exchange::reconcile(Link& link) {
    // Keep room for replies and heartbeats. Large demand changes continue
    // on the next scan without forcing a reconnect at the queue boundary.
    constexpr auto threshold = config::network_control_frames / 2;
    const auto now = Clock::now();
    for (auto it = link.incoming.begin(); it != link.incoming.end();) {
        const auto id = it->first;
        auto& subscription = it->second;
        const auto found = demands.find(subscription.demand.name);
        if (found != demands.end() && found->second.id == id) {
            if (now >= subscription.response) {
                link.failed = true;
                return;
            }
            for (auto& [publisher, source] : subscription.sources) {
                if (now >= source.progress) {
                    link.failed = true;
                    return;
                }
                if (source.writer && source.writer->quarantined()) {
                    source.invalid = true;
                    subscription.failure = source.name + " incompatible typed fields";
                    source.writer.reset();
                }
            }
            ++it;
            continue;
        }
        if (link.control.size() >= threshold) {
            return;
        }

        for (auto& [publisher, source] : subscription.sources) {
            retire(link, source);
        }
        link.cancelling[id] = now + config::network_io_timeout;
        wire::Writer cancel(Kind::Cancel);
        cancel.u64(id);
        link.control_frame(cancel.take());
        it = link.incoming.erase(it);
    }

    const auto prefix = "@" + link.peer.name + "/";
    for (auto it = demands.lower_bound(prefix); it != demands.end() && it->first.starts_with(prefix); ++it) {
        const auto& demand = it->second;
        if (link.incoming.contains(demand.id)) {
            continue;
        }
        if (link.control.size() >= threshold || link.incoming.size() >= config::network_pending_streams) {
            return;
        }

        auto& entry = link.incoming[demand.id];
        entry.demand = demand;
        entry.response = now + config::network_io_timeout;
        entry.meter = meter(link, demand.name, demand.id, false);
        wire::Writer request(Kind::Subscribe);
        request.u64(demand.id);
        request.u64(demand.schema);
        request.text(std::string_view(demand.name).substr(prefix.size()));
        link.control_frame(request.take());
    }
}

bool Exchange::subscribe(Connection connection, wire::Reader& input) {
    const auto id = input.u64();
    const auto schema = input.u64();
    auto name = input.text();
    auto& link = links.at(connection);
    if (!input.done() || !id || !schema || !wire::topic_name(name) ||
        link.outgoing_streams.contains(id) || link.outgoing_streams.size() >= config::network_pending_streams) {
        return false;
    }

    auto& feed = feeds_[{name, schema}];
    if (!feed) {
        if (feeds_.size() > config::network_pending_streams) {
            feeds_.erase({name, schema});
            return false;
        }
        feed = std::make_shared<Feed>();
        feed->topic = name;
        feed->schema = schema;
    }
    // Close the old accounting interval before the new peer joins it.
    account_reader(*feed);
    if (!feed->readers.emplace(connection, id).second) {
        return false;
    }

    auto& stream = link.outgoing_streams[id];
    stream.subscribed_ns = osal::monotonic_nanoseconds();
    stream.feed = feed;
    stream.meter = meter(link, name, id, true);
    feed->refresh = {};
    return true;
}

void Exchange::unsubscribe(Connection connection, Id id, bool disconnected) {
    auto& link = links.at(connection);
    auto& stream = link.outgoing_streams.at(id);
    auto& feed = *stream.feed;
    account_reader(feed);
    if (disconnected) {
        retain({link.peer.vid, id, true, feed.topic}, stream.meter);
    }
    feed.readers.erase(connection);
    if (feed.readers.empty()) {
        feeds_.erase({feed.topic, feed.schema});
    }
    payload_.remove_pending(link, id);
    link.pending_sources.erase(id);
    link.outgoing_streams.erase(id);
}

void Exchange::detach(Connection connection) {
    auto& link = links.at(connection);
    while (!link.outgoing_streams.empty()) {
        unsubscribe(connection, link.outgoing_streams.begin()->first, true);
    }
    for (auto& [id, subscription] : link.incoming) {
        retain({link.peer.vid, id, false, subscription.demand.name}, subscription.meter);
    }
    // Includes incomplete incoming bodies. Erasing the link destroys their
    // private copies and relinquishes every local import from this peer.
    payload_.release(link, link.held);
    links.erase(connection);
}

bool Exchange::frame(Connection connection, wire::Reader& input) {
    auto& link = links.at(connection);
    switch (input.kind) {
    case Kind::Ping:
        return input.done();
    case Kind::Subscribe:
        return subscribe(connection, input);
    case Kind::Cancel: {
        const auto id = input.u64();
        if (!input.done() || !link.outgoing_streams.contains(id)) {
            return false;
        }

        unsubscribe(connection, id);
        wire::Writer ack(Kind::Cancelled);
        ack.u64(id);
        return link.control_frame(ack.take());
    }
    case Kind::Cancelled: {
        const auto id = input.u64();
        return input.done() && link.cancelling.erase(id) == 1;
    }
    case Kind::Data: {
        const auto chunk = wire::data(input);
        return chunk && receive(link, *chunk);
    }
    case Kind::Report:
        return summary(link, input);
    case Kind::Page:
    case Kind::List:
        return catalog(link, input);
    case Kind::Status:
    case Kind::Retire:
    case Kind::Source:
        break;
    default:
        return false;
    }

    const auto id = input.u64();
    auto stream = link.incoming.find(id);
    if (stream == link.incoming.end()) {
        return link.cancelling.contains(id);
    }
    if (input.kind == Kind::Status) {
        const auto status = input.u8();
        if (!input.done() || status > static_cast<unsigned>(wire::Status::Busy)) {
            return false;
        }

        stream->second.status = static_cast<wire::Status>(status);
        stream->second.response = Deadline::max();
        return true;
    }

    const auto publisher = input.u64();
    auto& sources = stream->second.sources;
    if (input.kind == Kind::Retire) {
        auto it = sources.find(publisher);
        if (!input.done() || it == sources.end()) {
            return false;
        }

        retire(link, it->second);
        sources.erase(it);
        return true;
    }

    const auto maximum = input.u64();
    const auto slots = input.u32();
    auto name = input.text();
    if (!input.done() || !publisher || !slots || !maximum || maximum > config::network_message_bytes ||
        stream->second.status != wire::Status::Active ||
        name.empty() || sources.size() >= config::message_bus_default_publishers_per_topic) {
        return false;
    }

    auto [source, inserted] = sources.try_emplace(publisher);
    if (inserted) {
        source->second.name = std::move(name);
        source->second.maximum = maximum;
        source->second.slots = wire::import_slots(maximum, slots);
    }
    return inserted;
}
}
