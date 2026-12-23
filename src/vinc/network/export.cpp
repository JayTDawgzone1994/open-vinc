#include "exchange.hpp"

namespace vinc::network {
namespace {
void announce(Link& link, Id id, Export& stream) {
    // The control queue is empty here. Even a complete replacement of a
    // Topic's Publisher set must leave room for command replies and pings.
    static_assert(2 * config::message_bus_default_publishers_per_topic + 1 <=
                  config::network_control_frames / 2);
    auto& feed = *stream.feed;
    for (auto it = stream.announced.begin(); it != stream.announced.end();) {
        if (feed.publishers.contains(*it)) {
            ++it;
            continue;
        }

        wire::Writer retire(wire::Kind::Retire);
        retire.u64(id);
        retire.u64(*it);
        link.control_frame(retire.take());
        it = stream.announced.erase(it);
    }

    if (stream.reported != feed.status) {
        wire::Writer status(wire::Kind::Status);
        status.u64(id);
        status.u8(static_cast<std::uint8_t>(feed.status));
        link.control_frame(status.take());
        stream.reported = feed.status;
    }

    for (const auto& [key, publisher] : feed.publishers) {
        if (!stream.announced.insert(key).second) {
            continue;
        }

        wire::Writer source(wire::Kind::Source);
        source.u64(id);
        source.u64(key);
        source.u64(std::min<Id>(publisher.stats.max_message_bytes, config::network_message_bytes));
        source.u32(publisher.stats.effective_slots);
        source.text(publisher.name);
        link.control_frame(source.take());
    }
}
}

void Link::schedule_sources(Id id, const Export& stream) {
    const auto& feed = *stream.feed;
    if (stream.reported != feed.status || stream.announced.size() != feed.publishers.size() ||
        std::any_of(stream.announced.begin(), stream.announced.end(), [&](Id publisher) {
            return !feed.publishers.contains(publisher);
        })) {
        pending_sources.insert(id);
    }
}

void Exchange::account_reader(Feed& feed) {
    if (!feed.subscriber) {
        return;
    }

    const auto stats = feed.subscriber->stats();
    const auto lost = stats.lost_messages - feed.lost;
    const auto oversized = stats.oversized_messages - feed.oversized;
    if (!lost && !oversized) {
        return;
    }

    for (const auto& [connection, demand] : feed.readers) {
        auto& meter = *links.at(connection).outgoing_streams.at(demand).meter;
        Counts::add(meter.bus_losses, lost);
        Counts::add(meter.bus_oversized, oversized);
        meter.dirty = true;
    }
    feed.lost = stats.lost_messages;
    feed.oversized = stats.oversized_messages;
}

void Exchange::update(Feed& feed, Deadline deadline) {
    feed.refresh = Clock::now() + config::network_refresh_interval;
    auto current = client_.inspect_topic(feed.topic, deadline);
    if (!current) {
        failure = feed.topic + " " + error_to_string(current.error());
        return;
    }

    account_reader(feed);
    feed.publishers.clear();
    if (!*current || (*current)->publishers.empty()) {
        feed.status = wire::Status::Waiting;
    } else if ((*current)->schema != feed.schema) {
        feed.status = wire::Status::Mismatch;
    } else {
        if (!feed.subscriber) {
            // The manager rechecks the live Publisher and schema atomically.
            // An idle remote request cannot reserve a local Topic.
            auto reader = message_bus::detail::ImageAccess::subscribe_export(client_, feed.topic, feed.schema,
                {.start = message_bus::StartPosition::NewOnly, .max_message_bytes = config::network_message_bytes});
            if (reader) {
                feed.subscriber.emplace(std::move(*reader));
                feed.lost = 0;
                feed.oversized = 0;
            } else {
                failure = feed.topic + " " + error_to_string(reader.error());
            }
        }

        feed.status = feed.subscriber ? wire::Status::Active : wire::Status::Busy;
        if (feed.subscriber) {
            for (auto& publisher : (*current)->publishers) {
                feed.publishers.emplace(publisher.id, std::move(publisher));
            }
        }
    }
    if (feed.status != wire::Status::Active) {
        feed.subscriber.reset();
    }

    // Retire queued images immediately, even for peers that have not yet
    // transmitted the first announcement. TCP preserves in-flight order.
    for (auto it = feed.sequences.begin(); it != feed.sequences.end();) {
        if (feed.publishers.contains(it->first)) {
            ++it;
            continue;
        }

        for (const auto& [connection, id] : feed.readers) {
            payload_.remove_pending(links.at(connection), id, it->first);
        }
        it = feed.sequences.erase(it);
    }
    for (const auto& [connection, id] : feed.readers) {
        auto& link = links.at(connection);
        link.schedule_sources(id, link.outgoing_streams.at(id));
    }
}

void PayloadBudget::remove_pending(Link& link, Id demand, Id publisher) {
    std::erase_if(link.pending, [&](const Outgoing& item) {
        if (item.demand != demand || (publisher && item.message->data->publisher_id != publisher)) {
            return false;
        }

        dequeue(link, item.message);
        return true;
    });
}

void PayloadBudget::dequeue(Link& link, const Image& image) {
    const auto bytes = image->data->payload_capacity;
    link.held -= bytes;
    if (--image->queued == 0) {
        retained_ -= bytes;
    }
}

void PayloadBudget::enqueue(Link& link, Outgoing outgoing, Meter& meter) {
    auto& image = *outgoing.message;
    const auto bytes = image.data->payload_capacity;
    while (link.pending.size() >= config::network_queued_messages ||
           bytes > config::network_peer_bytes - link.held ||
           (!image.queued && bytes > config::network_service_bytes - retained_)) {
        auto oldest = std::find_if(link.pending.begin(), link.pending.end(), [&](const Outgoing& item) {
            return item.demand == outgoing.demand && item.offset == 0;
        });
        meter.local.record(true);
        meter.dirty = true;
        if (oldest == link.pending.end()) {
            return;
        }

        dequeue(link, oldest->message);
        link.pending.erase(oldest);
    }
    link.held += bytes;
    if (image.queued++ == 0) {
        retained_ += bytes;
    }
    link.pending.push_back(std::move(outgoing));
}

void Exchange::publish(Feed& feed, Image image) {
    const auto publisher = image->data->publisher_id;
    if (!feed.publishers.contains(publisher)) {
        update(feed, Clock::now() + config::network_refresh_interval);
        if (!feed.publishers.contains(publisher)) {
            return;
        }
    }

    const auto sequence = ++feed.sequences[publisher];
    for (const auto& [connection, demand] : feed.readers) {
        auto& link = links.at(connection);
        auto& stream = link.outgoing_streams.at(demand);
        // A late joiner shares the reader but must not inherit its backlog.
        if (!link.failed && image->data->monotonic_timestamp >= stream.subscribed_ns) {
            payload_.enqueue(link, {demand, sequence, image}, *stream.meter);
        }
    }
}

bool Exchange::pump() {
    if (feeds_.empty()) {
        return false;
    }

    const auto now = Clock::now();
    // All periodic inspections share one budget. A delayed central response
    // cannot grant a fresh full timeout to each remaining Topic in the batch.
    const auto deadline = now + config::network_refresh_interval;
    auto it = feeds_.upper_bound(last_feed_);
    bool active = false;
    const auto budget = std::min(config::network_work_per_cycle, feeds_.size());
    for (std::size_t checked = 0; checked < budget; ++checked) {
        if (Clock::now() >= deadline) {
            break;
        }
        if (it == feeds_.end()) {
            it = feeds_.begin();
        }
        last_feed_ = it->first;
        auto& feed = *it->second;
        ++it;
        if (now >= feed.refresh) {
            update(feed, deadline);
        }
        if (!feed.subscriber) {
            continue;
        }

        active = true;
        auto next = feed.subscriber->get_next();
        if (next) {
            // No Bus lease survives get_next(). Fan-out shares only a local immutable copy.
            publish(feed, std::make_shared<SharedImage>(std::move(*next)));
        } else if (!next.error().is(message_bus::ErrorCode::NoNewData)) {
            failure = feed.topic + " " + error_to_string(next.error());
            account_reader(feed);
            feed.subscriber.reset();
        }
    }
    return active;
}

wire::Bytes Exchange::next_frame(Link& link) {
    // Do not expand an entire topology change into the bounded control queue.
    // One stream at a time, before any payload referencing its Publishers.
    while (link.control.empty() && !link.pending_sources.empty()) {
        auto next = link.pending_sources.upper_bound(link.source_cursor);
        if (next == link.pending_sources.end()) {
            next = link.pending_sources.begin();
        }

        link.source_cursor = *next;
        link.pending_sources.erase(next);
        announce(link, link.source_cursor, link.outgoing_streams.at(link.source_cursor));
    }
    if (!link.control.empty()) {
        auto frame = std::move(link.control.front());
        link.control.pop_front();
        return frame;
    }
    // Summaries never queue ahead of control or a fresh data burst. Under
    // sustained traffic allow one summary frame per cycle's worth of data.
    if (link.report_due != Deadline{}) {
        if (link.pending.empty() || link.data_since_report >= config::network_work_per_cycle) {
            link.data_since_report = 0;
            auto frame = next_report(link);
            if (!frame.empty()) {
                return frame;
            }
        } else {
            ++link.data_since_report;
        }
    }
    if (link.pending.empty()) {
        return {};
    }

    auto& outgoing = link.pending.front();
    const auto& image = *outgoing.message->data;
    auto bytes = image.image.bytes();
    auto chunk = bytes.subspan(outgoing.offset, std::min(wire::chunk_bytes, bytes.size() - outgoing.offset));
    auto frame = wire::data({outgoing.demand, image.publisher_id, outgoing.sequence, image.timestamp,
                             static_cast<std::uint32_t>(bytes.size()), outgoing.offset, chunk});
    outgoing.offset += static_cast<std::uint32_t>(chunk.size());
    if (outgoing.offset == bytes.size()) {
        link.completion = link.outgoing_streams.at(outgoing.demand).meter;
        payload_.dequeue(link, outgoing.message);
        link.pending.pop_front();
    }
    return frame;
}
}
