#include "exchange.hpp"

#include <vinc/message_bus/detail/topic_address.hpp>

namespace vinc::network {
namespace {
std::string display_name(std::string_view value) {
    std::string result(value);
    // Topic strings from a peer must not emit terminal control sequences.
    for (char& ch : result) {
        if (static_cast<unsigned char>(ch) < 32 || ch == 127) {
            ch = '?';
        }
    }
    return result;
}

std::string_view status_name(wire::Status status) {
    switch (status) {
    case wire::Status::Waiting:
        return "waiting for publisher";
    case wire::Status::Active:
        return "active";
    case wire::Status::Mismatch:
        return "schema mismatch";
    case wire::Status::Busy:
        return "source unavailable, retrying";
    }
    return "unknown";
}

void print_stats(std::ostream& out, Snapshot snapshot) {
    out << " recent[" << snapshot.recent.display() << "] total[" << snapshot.total.display() << ']';
}
}

bool Exchange::catalog(Link& link, wire::Reader& reader) {
    if (reader.kind == wire::Kind::List) {
        const auto cursor = reader.u64();
        if (!reader.done() || (cursor && (cursor != link.issued_cursor || link.catalog_after.empty()))) {
            return false;
        }

        // The Bus continuation may itself be an imported @peer/topic, even
        // for an entirely filtered page. Never expose that key on the wire.
        message_bus::TopicQuery query;
        if (cursor) {
            query.cursor = link.catalog_after;
        }
        auto page = client_.query_topics(std::move(query), Clock::now() + config::network_refresh_interval);
        if (!page) {
            failure = error_to_string(page.error());
            return false;
        }

        wire::Writer output(wire::Kind::Page);
        link.catalog_after = std::move(page->next);
        output.u64(link.catalog_after.empty() ? 0 : ++link.issued_cursor);
        for (const auto& topic : page->topics) {
            if (topic.publishers && wire::topic_name(topic.name)) {
                output.text(topic.name);
                output.u64(topic.schema);
            }
        }
        return link.control_frame(output.take());
    }

    if (!link.list_pending) {
        return false;
    }

    std::ostringstream out;
    const auto next = reader.u64();
    out << "topics from " << link.peer.name << '\n';
    constexpr auto maximum_rows = max_frame_bytes / (wire::name_bytes + sizeof(Id) + sizeof(std::uint16_t));
    std::size_t count = 0;
    while (!reader.done()) {
        auto topic = reader.text();
        auto hash = reader.u64();
        if (!wire::topic_name(topic) || !hash || ++count > maximum_rows) {
            return false;
        }

        auto type = lookup ? lookup(hash) : std::string_view{};
        out << display_name(topic) << " hash=" << hash << " type="
            << (type.empty() ? "unknown type" : type) << '\n';
    }
    if (next) {
        out << "next=" << next;
    }
    link.catalog_next = next;
    link.catalog = out.str();
    link.list_pending = false;
    return true;
}

std::shared_ptr<Meter> Exchange::meter(const Link& link, const std::string& topic, Id id, bool sending) {
    std::shared_ptr<Meter> item;
    auto retained = retained_meters_.extract(MeterKey{link.peer.vid, id, sending, topic});
    if (!retained.empty()) {
        item = std::move(retained.mapped());
        expiry_.erase({item->expires, item->generation});
    }
    if (!item || item->expires <= Clock::now()) {
        item = std::make_shared<Meter>();
        item->peer = link.peer.name;
        // A supervised service restart gets a new origin even if the App VID survives.
        generation_ = std::max(generation_ + 1, static_cast<Id>(Clock::now().time_since_epoch().count()));
        item->generation = generation_;
    }
    item->expires = Deadline::max();
    item->last_remote = {};
    item->remote_order = 0;
    item->remote_generation = 0;
    item->remote_bus_losses = 0;
    item->remote_bus_oversized = 0;
    item->dirty = true;
    return item;
}

void Exchange::retain(MeterKey key, const std::shared_ptr<Meter>& item) {
    item->expires = Clock::now() + config::network_statistics_retention;
    item->last_remote = {};
    expiry_.emplace(std::pair{item->expires, item->generation}, key);
    retained_meters_.emplace(std::move(key), item);
    if (expiry_.size() > config::network_pending_streams) {
        retained_meters_.erase(expiry_.begin()->second);
        expiry_.erase(expiry_.begin());
    }
}

namespace {
// A Report carries whole, fixed-width records. No partial record can cross
// a frame boundary. The common header is magic, protocol version and kind.
constexpr std::size_t header_bytes = sizeof(std::uint32_t) + sizeof(std::uint16_t) + sizeof(std::uint8_t);
constexpr std::size_t record_bytes = 9 * sizeof(Id) + sizeof(std::uint8_t);
constexpr std::size_t records_per_frame = (max_frame_bytes - header_bytes) / record_bytes;
static_assert(records_per_frame > 0);

void append_summary(wire::Writer& output, bool sending, Id id, Meter& item, Deadline now) {
    output.u64(id);
    output.u8(sending);
    output.u64(item.generation);
    output.u64(++item.order);
    const auto stats = item.local.read(now);
    output.u64(stats.recent.completed);
    output.u64(stats.recent.dropped);
    output.u64(stats.total.completed);
    output.u64(stats.total.dropped);
    // The export reader can skip an image before it reaches the transfer
    // queue. These diagnostics never contribute to the pressure drop rate.
    output.u64(sending ? item.bus_losses : 0);
    output.u64(sending ? item.bus_oversized : 0);

    // A new sample can still be in the open second. Revisit it after the
    // boundary and refresh until it ages out, then only renew idle snapshots.
    const bool changing = item.dirty || stats.recent.completed || stats.recent.dropped;
    item.refresh = now + (changing ? config::network_statistics_interval : config::network_io_timeout / 2);
    item.dirty = false;
}

}

void Exchange::reports(Deadline now) {
    while (!expiry_.empty() && expiry_.begin()->first.first <= now) {
        retained_meters_.erase(expiry_.begin()->second);
        expiry_.erase(expiry_.begin());
    }

    // Coalesce missed intervals without restarting a slow peer's scan.
    for (auto& [connection, link] : links) {
        if (!link.incoming.empty() || !link.outgoing_streams.empty()) {
            link.report_due = now;
        }
    }
}

wire::Bytes Exchange::next_report(Link& link) {
    const auto now = std::max(Clock::now(), link.report_due);
    std::optional<wire::Writer> output;
    std::size_t rows = 0;
    auto visit = [&](auto& streams, bool sending) {
        auto it = streams.upper_bound(link.report_cursor);
        while (it != streams.end() && rows < records_per_frame) {
            auto& [id, stream] = *it++;
            link.report_cursor = id;
            auto& meter = *stream.meter;
            if (!meter.dirty && meter.refresh > now) {
                continue;
            }

            if (!output) {
                output.emplace(wire::Kind::Report);
            }
            append_summary(*output, sending, id, meter, now);
            ++rows;
        }
        if (it != streams.end()) {
            return false;
        }

        link.report_cursor = 0;
        return true;
    };

    // Store only the last visited ID. Cancellations and insertions between
    // frames never invalidate an iterator or leave an obsolete report queued.
    if (!link.report_sending && visit(link.incoming, false)) {
        link.report_sending = true;
    }
    if (link.report_sending && visit(link.outgoing_streams, true)) {
        link.report_sending = false;
        link.report_due = {};
    }
    return output ? output->take() : wire::Bytes{};
}

bool Exchange::summary(Link& link, wire::Reader& input) {
    auto probe = input;
    const auto size = probe.rest().size();
    if (!probe.done() || !size || size % record_bytes || size / record_bytes > records_per_frame) {
        return false;
    }

    struct Update {
        Meter* meter;
        Id generation;
        Id order;
        Snapshot stats;
        Id bus_losses;
        Id bus_oversized;
    };
    std::vector<Update> updates;
    updates.reserve(size / record_bytes);
    for (std::size_t index = 0; index < size / record_bytes; ++index) {
        const auto id = input.u64();
        const auto sending = input.u8();
        const auto generation = input.u64();
        const auto order = input.u64();
        Snapshot stats{{input.u64(), input.u64()}, {input.u64(), input.u64()}};
        const auto bus_losses = input.u64();
        const auto bus_oversized = input.u64();
        if (!id || sending > 1 || !generation || !order ||
            (!sending && (bus_losses || bus_oversized)) ||
            stats.recent.completed > stats.total.completed || stats.recent.dropped > stats.total.dropped) {
            return false;
        }

        Meter* meter = nullptr;
        if (sending) {
            if (link.cancelling.contains(id)) {
                continue;
            }
            auto found = link.incoming.find(id);
            if (found == link.incoming.end()) {
                return false;
            }

            meter = found->second.meter.get();
        } else {
            auto found = link.outgoing_streams.find(id);
            if (found == link.outgoing_streams.end()) {
                return false;
            }

            meter = found->second.meter.get();
        }
        if (meter->remote_generation && meter->remote_generation != generation) {
            return false;
        }
        updates.push_back({meter, generation, order, stats, bus_losses, bus_oversized});
    }
    if (!input.done()) {
        return false;
    }

    // A malformed trailing record must not update an earlier valid row.
    const auto now = Clock::now();
    for (const auto& update : updates) {
        auto& item = *update.meter;
        if (update.order <= item.remote_order) {
            continue;
        }

        item.remote = update.stats;
        item.remote_bus_losses = update.bus_losses;
        item.remote_bus_oversized = update.bus_oversized;
        item.remote_generation = update.generation;
        item.remote_order = update.order;
        item.last_remote = now;
    }
    return true;
}

namespace {
void print_meter(std::ostream& out, std::string_view topic, Id vid, Meter& meter, bool sending, Deadline now) {
    using Seconds = std::chrono::seconds;
    out << (sending ? "send " : "receive ") << display_name(topic)
        << " peer=" << meter.peer << " vid=" << vid << " generation=" << meter.generation
        << " age_s=" << std::chrono::duration_cast<Seconds>(now - meter.start).count();
    print_stats(out, meter.local.read(now));
    if (sending) {
        out << " bus_lost=" << meter.bus_losses << " bus_oversized=" << meter.bus_oversized;
    }
    out << "\n  peer " << (sending ? "receive" : "send");
    if (meter.last_remote == Deadline{} || now - meter.last_remote >= config::network_io_timeout) {
        out << " unknown";
    } else {
        out << " generation=" << meter.remote_generation << " age_s="
            << std::chrono::duration_cast<Seconds>(now - meter.last_remote).count();
        print_stats(out, meter.remote);
        if (!sending) {
            out << " bus_lost=" << meter.remote_bus_losses << " bus_oversized=" << meter.remote_bus_oversized;
        }
    }
    out << '\n';
}
}

std::string Exchange::describe(std::string_view filter, const std::set<std::string>& conflicts) {
    const auto now = Clock::now();
    std::ostringstream out;
    std::set<std::string> active;
    const auto matches = [&](const std::string& topic, const std::string& peer, bool sending) {
        return filter.empty() || filter == topic || (sending && filter == "@" + peer + "/" + topic);
    };
    // Shell output runs on the service's own thread. Bound an overview even
    // when thousands of streams are present and allow exact lookups instead.
    const auto full = [&]() {
        return out.view().size() >= max_frame_bytes;
    };
    const auto truncated = [&]() {
        return out.str() + "more streams available, use network stats @name/topic";
    };

    for (auto& [connection, link] : links) {
        const auto prefix = conflicts.contains(link.peer.name) ? "name conflict, connected " : "";
        for (auto& [id, stream] : link.incoming) {
            if (!filter.empty() && filter != stream.demand.name) {
                continue;
            }

            active.insert(stream.demand.name);
            out << prefix << status_name(stream.status) << " publishers=" << stream.sources.size() << " ";
            print_meter(out, stream.demand.name, link.peer.vid, *stream.meter, false, now);
            if (!stream.failure.empty()) {
                out << "  last import diagnostic: " << display_name(stream.failure) << '\n';
            }
            if (full()) {
                return truncated();
            }
        }
        for (auto& [id, stream] : link.outgoing_streams) {
            if (matches(stream.feed->topic, link.peer.name, true)) {
                out << prefix << status_name(stream.feed->status) << " ";
                print_meter(out, stream.feed->topic, link.peer.vid, *stream.meter, true, now);
                if (full()) {
                    return truncated();
                }
            }
        }
    }
    for (const auto& [key, item] : retained_meters_) {
        if (item->expires <= now || !matches(key.topic, item->peer, key.sending)) {
            continue;
        }

        out << "disconnected ";
        print_meter(out, key.topic, key.vid, *item, key.sending, now);
        if (full()) {
            return truncated();
        }
    }
    for (const auto& [name, demand] : demands) {
        if ((filter.empty() || name == filter) && !active.contains(name)) {
            const auto peer = message_bus::detail::remote_instance(name);
            out << (conflicts.contains(std::string(peer)) ? "name conflict " : "waiting for peer ")
                << display_name(name) << '\n';
            if (full()) {
                return truncated();
            }
        }
    }
    return out.view().empty() ? "no matching streams" : out.str();
}
}
