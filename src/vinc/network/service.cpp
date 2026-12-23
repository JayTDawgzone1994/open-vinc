#include "service.hpp"
#include <vinc/osal/error.hpp>
#include <vinc/osal/socket_address.hpp>
#include <charconv>
#include <sstream>

namespace vinc::network {
namespace {
constexpr std::string_view connect_hint =
    " Check the peer listener, route and inbound firewall rules for the receiving app.";

std::string tcp_context(Direction direction, const Address& remote, std::string_view name) {
    std::ostringstream text;
    text << (direction == Direction::Outbound ? "TCP outbound" : "TCP inbound");
    if (!name.empty()) {
        text << " peer=" << name;
    }
    text << " remote=" << remote.ip << ':' << remote.port << ' ';
    return text.str();
}

std::string tcp_error(Direction direction, const Address& remote, std::string_view name, const Error& error) {
    auto text = tcp_context(direction, remote, name) + error_to_string(error);
    if (direction == Direction::Outbound && error.is(osal::ErrorCode::Timeout) &&
        error.is_operation(osal::ErrorOperation::ConnectSocket)) {
        text += connect_hint;
    }
    return text;
}

std::string link_timeout(const Link& link) {
    auto text = tcp_context(link.direction, link.remote, link.expected);
    if (link.direction == Direction::Outbound && !link.connected) {
        text += "Timed out waiting for TCP connection.";
        text += connect_hint;
    } else if (!link.peer.vid) {
        text += "Timed out waiting for Hello";
    } else {
        text += "Timed out waiting for peer traffic";
    }
    return text;
}

template <typename Integer>
bool parse_number(std::string_view text, Integer& result) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end && result != 0;
}

Result<wire::Identity> settings(const std::vector<std::string>& args, std::string& interface_ip,
                                std::map<std::string, Destination>& directory) {
    wire::Identity identity{};
    for (std::size_t index = 0; index < args.size(); index += 2) {
        if (index + 1 == args.size()) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
        }

        const auto& value = args[index + 1];
        if (args[index] == "--name") {
            identity.name = value;
        } else if (args[index] == "--port") {
            if (!parse_number(value, identity.port)) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
            }
        } else if (args[index] == "--vid") {
            if (!parse_number(value, identity.vid)) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
            }
        } else if (args[index] == "--interface") {
            interface_ip = value;
        } else if (args[index] == "--peer" && index + 3 < args.size()) {
            std::uint16_t port = 0;
            if (!vinc::detail::valid_instance_name(value) || !parse_number(args[index + 3], port)) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
            }

            directory[value].manual = Address{args[index + 2], port};
            index += 2;
        } else {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
        }
    }
    if (!vinc::detail::valid_instance_name(identity.name) || !identity.port || !identity.vid) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Start});
    }

    return identity;
}

void postpone(Destination& target) {
    const auto delay = config::network_refresh_interval * (1 << std::min(target.attempts, 8u));
    target.retry = Clock::now() + std::min(delay,
        std::chrono::duration_cast<std::chrono::milliseconds>(config::network_retry_max));
    target.attempts = std::min(target.attempts + 1, 8u);
}
}

Service::Service() = default;
Service::~Service() = default;

Result<void> Service::start(message_bus::Client& client, const std::vector<std::string>& args, MessageName lookup) {
    std::string interface_ip;
    auto service = std::make_unique<State>(client);
    auto identity = settings(args, interface_ip, service->directory);
    if (!identity) {
        return std::unexpected(identity.error());
    }

    service->identity = std::move(*identity);
    service->exchange.lookup = lookup;
    auto started = service->transport.start(interface_ip, service->identity.port);
    if (!started) {
        return std::unexpected(wrap_error(ErrorCode::TransportFailed, ErrorOperation::Start, started.error()));
    }

    state_ = std::move(service);
    return {};
}

Result<void> Service::poll() {
    try {
        return state_->step();
    } catch (const std::bad_alloc&) {
        // A partial frame may have changed several tables. Fail only the
        // supervised service and let central reconstruct live demand.
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Poll});
    }
}

Result<std::string> Service::command(const std::vector<std::string>& args) {
    return state_->command(args);
}

bool Destination::conflict() const {
    return std::any_of(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
        return candidate.vid != candidates.front().vid;
    });
}

std::optional<Address> Destination::resolve() const {
    if (conflict()) {
        return {};
    }

    if (manual) {
        return manual;
    }
    if (!candidates.empty()) {
        return candidates[attempts % candidates.size()].address;
    }

    return {};
}

void Service::State::beacon(const Event& event) {
    wire::Reader reader(event.bytes);
    auto info = wire::identity(reader);
    if (!info || reader.kind != wire::Kind::Beacon || info->vid == identity.vid) {
        return;
    }
    if (info->name == identity.name) {
        diagnostic = "duplicate local name " + identity.name;
        return;
    }
    if (!directory.contains(info->name) && directory.size() >= config::network_discovery_records) {
        diagnostic = "discovery capacity reached";
        return;
    }

    auto& candidates = directory[info->name].candidates;
    const Address address{event.source.ip, info->port};
    auto expires = Clock::now() + config::network_discovery_lease;
    for (auto& candidate : candidates) {
        if (candidate.address == address && candidate.vid == info->vid) {
            candidate.expires = expires;
            return;
        }
    }

    if (candidates.size() < config::network_max_connections) {
        candidates.push_back({address, info->vid, expires});
    }
}

void Service::State::connect(const std::string& name, Destination& target, Deadline now) {
    if (target.retry > now) {
        return;
    }
    for (const auto& [id, link] : exchange.links) {
        if (link.expected == name || link.peer.name == name) {
            return;
        }
    }

    const auto address = target.resolve();
    if (!address) {
        return;
    }

    auto connected = transport.connect(*address);
    if (!connected) {
        diagnostic = tcp_error(Direction::Outbound, *address, name, connected.error());
        postpone(target);
        return;
    }

    auto& link = exchange.links[*connected];
    link.direction = Direction::Outbound;
    link.expected = name;
    link.remote = *address;
}

void Service::State::disconnect(Connection id) {
    transport.close(id);
    auto found = exchange.links.find(id);
    if (found == exchange.links.end()) {
        return;
    }

    const auto& link = found->second;
    auto target = directory.find(link.expected);
    if (target != directory.end()) {
        postpone(target->second);
    }
    exchange.detach(id);
}

bool Service::State::handshake(Connection id, wire::Reader& reader) {
    auto& link = exchange.links.at(id);
    const auto reject = [&](std::string_view reason) {
        diagnostic = tcp_context(link.direction, link.remote, link.expected);
        diagnostic += reason;
        return false;
    };
    if (reader.kind != wire::Kind::Hello) {
        return reject("expected Hello as first frame");
    }

    auto peer = wire::identity(reader);
    if (!peer) {
        return reject("invalid Hello");
    }
    if (peer->name == identity.name || peer->vid == identity.vid) {
        return reject("Hello conflicts with local identity");
    }

    const bool outgoing = link.direction == Direction::Outbound;
    if (outgoing && peer->name != link.expected) {
        return reject("unexpected Hello from " + peer->name);
    }

    auto known = directory.find(peer->name);
    if (known != directory.end()) {
        const auto& candidates = known->second.candidates;
        if (known->second.conflict() || (!candidates.empty() && candidates.front().vid != peer->vid)) {
            return reject("name conflict " + peer->name);
        }
    }

    // On a simultaneous open the smaller VID keeps its outbound socket.
    // Both sides make the same choice. An established peer is never displaced
    // by a second VID claiming its name.
    Connection replace = 0;
    for (const auto& [other_id, other] : exchange.links) {
        if (id == other_id || other.peer.name.empty()) {
            continue;
        }
        if (other.peer.vid == peer->vid && other.peer.name != peer->name) {
            return reject("VID already used by " + other.peer.name);
        }
        if (other.peer.name != peer->name) {
            continue;
        }
        if (other.peer.vid != peer->vid) {
            return reject("name conflict " + peer->name);
        }
        if (other.direction == link.direction || outgoing != (identity.vid < peer->vid)) {
            return reject("duplicate connection to " + peer->name);
        }
        replace = other_id;
    }
    if (replace) {
        disconnect(replace);
    }

    link.peer = *peer;
    link.expected = peer->name;
    if (known != directory.end()) {
        known->second.attempts = 0;
    }
    exchange.reconcile(link);
    return true;
}

void Service::State::event(const Event& event) {
    const auto id = event.connection;
    if (event.kind == Event::Kind::Announcement) {
        beacon(event);
        return;
    }
    if (event.kind == Event::Kind::Connected) {
        auto& link = exchange.links[id];
        link.remote = event.source;
        link.direction = event.direction;
        link.connected = true;
        link.control_frame(wire::identity(wire::Kind::Hello, identity));
        link.ping = Clock::now() + config::network_announcement_interval;
        return;
    }
    auto found = exchange.links.find(id);
    if (event.kind == Event::Kind::Closed) {
        if (event.error) {
            // Activation can fail before Connected. The socket still owns the
            // actual endpoint even if the directory changed in the meantime.
            std::string_view name;
            if (found != exchange.links.end()) {
                name = found->second.expected;
            }
            diagnostic = tcp_error(event.direction, event.source, name, *event.error);
        }
        disconnect(id);
        return;
    }

    if (found == exchange.links.end()) {
        return;
    }
    auto& link = found->second;
    if (event.kind == Event::Kind::Sent) {
        link.sent();
        return;
    }

    wire::Reader reader(event.bytes);
    if (!link.peer.vid) {
        if (!handshake(id, reader)) {
            disconnect(id);
            return;
        }
    } else if (!exchange.frame(id, reader)) {
        diagnostic = tcp_context(link.direction, link.remote, link.expected) + "rejected frame";
        disconnect(id);
        return;
    }
    link.received = Clock::now();
}

void Service::State::refresh(Deadline now) {
    if (now >= next_beacon && transport.discovering()) {
        next_beacon = now + config::network_announcement_interval;
        auto result = transport.announce(wire::identity(wire::Kind::Beacon, identity));
        if (!result) {
            diagnostic = error_to_string(result.error());
        }
    }

    for (auto it = directory.begin(); it != directory.end();) {
        auto& [name, target] = *it;
        std::erase_if(target.candidates, [&](const Candidate& item) { return item.expires <= now; });
        if (!target.manual && target.candidates.empty()) {
            it = directory.erase(it);
            continue;
        }

        auto prefix = "@" + name + "/";
        auto first = exchange.demands.lower_bound(prefix);
        if (target.manual || (first != exchange.demands.end() && first->first.starts_with(prefix))) {
            connect(name, target, now);
        }
        ++it;
    }
    for (auto& [id, link] : exchange.links) {
        if (now - link.received > config::network_io_timeout) {
            if (!link.failed) {
                diagnostic = link_timeout(link);
            }
            link.failed = true;
        } else if (link.peer.vid && now >= link.ping) {
            link.control_frame(wire::Writer(wire::Kind::Ping).take());
            link.ping = now + config::network_announcement_interval;
        }
    }
}

void Service::State::send_pending() {
    for (auto it = exchange.links.begin(); it != exchange.links.end();) {
        auto& [id, link] = *it++;
        if (link.failed) {
            disconnect(id);
            continue;
        }
        if (!transport.writable(id)) {
            continue;
        }

        auto frame = exchange.next_frame(link);
        if (frame.empty()) {
            continue;
        }

        auto status = transport.send(id, frame);
        if (!status) {
            diagnostic = tcp_error(link.direction, link.remote, link.expected, status.error());
            disconnect(id);
        }
    }
}

Result<void> Service::State::step() {
    auto timeout = immediate ? config::network_sample_wait : config::network_idle_poll;
    auto events = transport.poll(timeout);
    if (!events) {
        return std::unexpected(wrap_error(ErrorCode::TransportFailed, ErrorOperation::Poll, events.error()));
    }

    for (const auto& item : *events) {
        event(item);
    }
    const auto now = Clock::now();
    exchange.maintain(now);
    if (now >= next_refresh) {
        refresh(now);
        next_refresh = now + config::network_refresh_interval;
    }
    if (now >= next_report) {
        exchange.reports(now);
        next_report = now + config::network_statistics_interval;
    }

    immediate = exchange.pump();

    send_pending();
    return {};
}

Result<std::string> Service::State::command(const std::vector<std::string>& args) {
    const Error invalid{ErrorCode::InvalidArgument, ErrorOperation::Command};
    if (args.empty()) {
        return std::unexpected(invalid);
    }

    std::ostringstream output;
    if (args.front() == "status" && args.size() == 1) {
        const auto count = std::count_if(exchange.links.begin(), exchange.links.end(),
            [](const auto& pair) { return pair.second.peer.vid != 0; });
        output << "network running=1 name=" << identity.name << " vid=" << identity.vid
               << " port=" << identity.port << " discovery=" << transport.discovering()
               << " connections=" << count << " demands=" << exchange.demands.size();
        if (auto reason = transport.discovery_error()) {
            output << "\ndiscovery: " << error_to_string(*reason);
        }
        if (!diagnostic.empty()) {
            output << "\nlast network diagnostic: " << diagnostic;
        }
        if (!exchange.failure.empty()) {
            output << "\nlast Bus diagnostic: " << exchange.failure;
        }
        return output.str();
    }
    std::set<std::string> conflicts;
    if (args.front() == "peers" || args.front() == "stats") {
        for (const auto& [name, target] : directory) {
            if (target.conflict()) {
                conflicts.insert(name);
            }
        }
        // An established peer can outlive its own beacon. A different VID
        // advertising its name is still a conflict, not a replacement.
        for (const auto& [id, link] : exchange.links) {
            auto found = directory.find(link.peer.name);
            if (found != directory.end() && !found->second.candidates.empty() &&
                found->second.candidates.front().vid != link.peer.vid) {
                conflicts.insert(link.peer.name);
            }
        }
    }
    if (args.front() == "peers" && args.size() == 1) {
        for (const auto& [id, link] : exchange.links) {
            if (link.peer.vid) {
                output << link.peer.name << " connected vid=" << link.peer.vid << " ip=" << link.remote.ip
                       << " rx=" << link.incoming.size() << " tx=" << link.outgoing_streams.size() << '\n';
            }
        }
        for (const auto& [name, target] : directory) {
            output << name << (conflicts.contains(name) ? " conflict" : " discovered");
            if (target.manual) {
                output << " manual=" << target.manual->ip << ':' << target.manual->port;
            }
            for (const auto& peer : target.candidates) {
                output << " vid=" << peer.vid << " at " << peer.address.ip << ':' << peer.address.port;
            }
            output << '\n';
        }
        return output.str().empty() ? "no peers" : output.str();
    }
    if (args.front() == "stats" && args.size() <= 2) {
        return exchange.describe(args.size() == 2 ? args[1] : "", conflicts);
    }
    if (args.size() < 2 || args[1] == identity.name || !vinc::detail::valid_instance_name(args[1])) {
        return std::unexpected(invalid);
    }

    const auto& name = args[1];
    if (args.front() == "connect" && (args.size() == 3 || args.size() == 4)) {
        auto ip = osal::IPv4Address::parse(args[2]);
        std::uint16_t port = config::network_port;
        if (!ip || !ip->bytes.front() || ip->bytes.front() >= 224 ||
            (args.size() == 4 && !parse_number(args[3], port))) {
            return std::unexpected(invalid);
        }
        if (!directory.contains(name) && directory.size() >= config::network_discovery_records) {
            return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::Connect});
        }

        auto& target = directory[name];
        target.manual = Address{ip->to_string(), port};
        target.retry = {};
        target.attempts = 0;
        connect(name, target, Clock::now());
        return "manual endpoint recorded for " + name;
    }
    if (args.front() == "topics" && args.size() <= 3) {
        const std::string cursor = args.size() == 3 ? args[2] : "";
        Id token = 0;
        if (!cursor.empty() && !parse_number(cursor, token)) {
            return std::unexpected(invalid);
        }

        for (auto& [id, link] : exchange.links) {
            if (link.peer.name != name) {
                continue;
            }
            if (link.catalog_cursor == cursor && !link.catalog.empty()) {
                return std::exchange(link.catalog, {});
            }
            if (!link.list_pending) {
                if (token && token != link.catalog_next) {
                    return std::unexpected(invalid);
                }
                if (link.control.size() >= config::network_control_frames / 2) {
                    return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::Command});
                }
                wire::Writer request(wire::Kind::List);
                request.u64(token);
                link.control_frame(request.take());
                link.catalog_cursor = cursor;
                link.catalog.clear();
                link.list_pending = true;
                link.list_until = Clock::now() + config::network_io_timeout;
            }
            return "topic page pending, repeat the command";
        }

        auto found = directory.find(name);
        if (found != directory.end()) {
            connect(name, found->second, Clock::now());
            return "connection pending, repeat the command";
        }
        return std::unexpected(Error{ErrorCode::Unavailable, ErrorOperation::Command});
    }
    return std::unexpected(invalid);
}
}
