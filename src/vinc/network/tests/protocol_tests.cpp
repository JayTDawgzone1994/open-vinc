#include "protocol.hpp"
#include <iostream>

namespace {
using namespace vinc::network;
using namespace std::chrono_literals;

bool frames() {
    static_assert(wire::import_slots(1024, 64) == 64);
    static_assert(wire::import_slots(1024, UINT32_MAX) == wire::maximum_import_slots);
    static_assert(wire::import_slots(128ull * 1024 * 1024, UINT32_MAX) == 2);
    auto bytes = wire::identity(wire::Kind::Hello, {"robot1", 42, 31412});
    for (std::size_t length = 0; length < bytes.size(); ++length) {
        wire::Reader input{wire::View(bytes).first(length)};
        if (wire::identity(input)) {
            return false;
        }
    }

    wire::Reader hello(bytes);
    auto identity = wire::identity(hello);
    if (!identity || identity->name != "robot1" || identity->vid != 42 ||
        identity->port != 31412 || hello.kind != wire::Kind::Hello) {
        return false;
    }

    bytes[5] = std::byte{2};
    wire::Reader wrong(bytes);
    bytes[5] = std::byte{1};
    bytes.push_back(std::byte{0});
    wire::Reader extra(bytes);
    return wrong.kind == wire::Kind::Invalid && !wire::identity(extra) &&
        wire::topic_name(std::string(256, 'x')) && !wire::topic_name(std::string(257, 'x')) &&
        !wire::topic_name("@peer/import") && !wire::topic_name("p.name") &&
        !wire::topic_name("!peer/image") && !wire::topic_name("!/source/target/image");
}

bool chunks() {
    wire::Bytes body(wire::chunk_bytes + 1, std::byte{7});
    const auto size = static_cast<std::uint32_t>(body.size());
    const auto view = wire::View(body);
    wire::Chunk first{1, 2, 3, 4, size, 0, view.first(wire::chunk_bytes)};
    const auto tail = wire::data({1, 2, 3, 4, size, wire::chunk_bytes, view.last(1)});
    auto head = wire::data(first);
    wire::Reader a(head);
    wire::Reader b(tail);
    auto one = wire::data(a);
    auto two = wire::data(b);
    wire::Assembly assembly;
    if (!one || !two || assembly.append(*two, true) || !assembly.append(*one, true) ||
        assembly.complete() || assembly.append(*one, true) || !assembly.append(*two, true) ||
        !assembly.complete() || assembly.buffer != body || assembly.append(*one, true)) {
        return false;
    }

    wire::Assembly dropped;
    if (!dropped.append(*one, false) || !dropped.append(*two, true) ||
        !dropped.discard || !dropped.buffer.empty() || !dropped.complete()) {
        return false;
    }

    first.size = UINT32_MAX;
    auto too_large = wire::data(first);
    wire::Reader overflow(too_large);
    head.pop_back();
    wire::Reader truncated(head);
    return !wire::data(overflow) && !wire::data(truncated);
}

bool statistics() {
    vinc::Deadline start{};
    Statistics stats(start);
    for (int index = 0; index < 359400; ++index) {
        stats.record(index < 160, start);
    }
    for (int index = 0; index < 600; ++index) {
        stats.record(index < 20, start + 1s);
    }

    auto all = stats.read(start + 10s);
    auto sample = stats.read(start + 11s);
    auto idle = stats.read(start + 12s);
    return all.recent.completed == 359820 && sample.recent.completed == 580 &&
        sample.recent.dropped == 20 && sample.recent.display().ends_with("3.33%") &&
        sample.total.display().ends_with("0.05%") && idle.total.dropped == 180 &&
        idle.recent.display().ends_with("—") && Counts{0, 1}.display().ends_with("100.00%");
}
}

int main() {
    if (!frames() || !chunks() || !statistics()) {
        std::cerr << "Network protocol or statistics contract failed\n";
        return 1;
    }

    return 0;
}
