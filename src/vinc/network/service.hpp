#pragma once
#include <vinc/network/service.hpp>
#include "exchange.hpp"

namespace vinc::network {
struct Candidate {
    Address address;
    Id vid = 0;
    Deadline expires{};
};

struct Destination {
    std::optional<Address> manual;
    std::vector<Candidate> candidates;
    Deadline retry{};
    unsigned attempts = 0;
    bool conflict() const;
    std::optional<Address> resolve() const;
};

struct Service::State {
    explicit State(message_bus::Client& client) : exchange(client) {}
    Exchange exchange;
    Transport transport;
    wire::Identity identity{};
    std::map<std::string, Destination> directory;
    Deadline next_beacon{};
    Deadline next_refresh{};
    Deadline next_report{};
    std::string diagnostic;
    bool immediate = false;

    void beacon(const Event&);
    void connect(const std::string&, Destination&, Deadline);
    void disconnect(Connection);
    bool handshake(Connection, wire::Reader&);
    void event(const Event&);
    void refresh(Deadline);
    void send_pending();
    Result<void> step();
    Result<std::string> command(const std::vector<std::string>&);
};
}
