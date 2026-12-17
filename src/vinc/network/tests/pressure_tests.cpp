#include "exchange.hpp"
#include <iostream>

namespace {
using namespace vinc::network;
using namespace std::chrono_literals;
namespace config = vinc::config;

// The budget counts adopted capacity. No need to allocate a 512 MiB test image.
Image sample(std::size_t capacity) {
    auto data = std::make_unique<vinc::message_bus::detail::ReceivedImage>();
    data->payload_capacity = capacity;
    data->publisher_id = 71;
    return std::make_shared<SharedImage>(std::move(data));
}

bool shared_capacity() {
    PayloadBudget budget;
    Meter meter;
    std::array<Link, 8> peers;
    auto image = sample(config::network_message_bytes);
    for (auto& peer : peers) {
        budget.enqueue(peer, {1, 1, image}, meter);
        if (peer.pending.size() != 1 || peer.held != config::network_message_bytes) {
            return false;
        }
    }

    Link first;
    Link second;
    if (!budget.reserve(first, config::network_peer_bytes) ||
        !budget.reserve(second, config::network_message_bytes) || budget.reserve(second, 1)) {
        return false;
    }

    for (auto& peer : peers) {
        budget.remove_pending(peer, 1);
        if (peer.held || !peer.pending.empty()) {
            return false;
        }
    }
    return image->queued == 0 && budget.reserve(second, config::network_message_bytes) &&
           !budget.reserve(first, 1);
}

bool independent_peers() {
    Link slow;
    Link fast;
    Meter slow_count;
    Meter fast_count;
    PayloadBudget budget;
    const auto maximum = config::network_queued_messages;
    for (Id sequence = 1; sequence <= maximum + 2; ++sequence) {
        auto image = sample(64);
        budget.enqueue(slow, {1, sequence, image}, slow_count);
        budget.enqueue(fast, {1, sequence, image}, fast_count);
        budget.dequeue(fast, fast.pending.front().message);
        fast.pending.pop_front();
        fast_count.local.record(false);
        // Once a segment was sent, it is ineligible for eviction.
        slow.pending.front().offset = 1;
    }
    if (slow.pending.size() != maximum || slow.pending.front().sequence != 1 ||
        slow.pending[1].sequence != 4 || fast.held != 0) {
        return false;
    }

    budget.enqueue(slow, {2, 1, sample(32)}, slow_count);
    budget.remove_pending(slow, 1, 71);
    const auto boundary = Clock::now() + 1s;
    auto fast_stats = fast_count.local.read(boundary);
    auto slow_stats = slow_count.local.read(boundary);
    return fast_stats.total.completed == maximum + 2 && !fast_stats.total.dropped &&
           slow_stats.total.dropped == 3 && !slow_stats.total.completed &&
           slow.held == 0 && slow.pending.empty();
}
}

int main() {
    if (!shared_capacity() || !independent_peers()) {
        std::cerr << "Failed per-peer isolation, shared charging or partial message eviction\n";
        return 1;
    }

    return 0;
}
