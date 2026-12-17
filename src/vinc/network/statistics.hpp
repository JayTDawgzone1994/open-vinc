#pragma once
#include <vinc/config.hpp>
#include <vinc/time.hpp>
#include <algorithm>
#include <array>
#include <limits>
#include <sstream>

namespace vinc::network {
using Clock = std::chrono::steady_clock;

struct Counts {
    std::uint64_t completed = 0;
    std::uint64_t dropped = 0;

    static void add(std::uint64_t& value, std::uint64_t n) {
        value += std::min(std::numeric_limits<std::uint64_t>::max() - value, n);
    }

    void merge(Counts other) {
        add(completed, other.completed);
        add(dropped, other.dropped);
    }

    std::string display() const {
        std::ostringstream out;
        out << "completed=" << completed << " dropped=" << dropped << " rate=";
        if (completed == 0 && dropped == 0) {
            out << "—";
        } else {
            out.precision(2);
            out << std::fixed << 100.0 * dropped / (double(completed) + dropped) << '%';
        }
        return out.str();
    }
};

struct Snapshot {
    Counts recent;
    Counts total;
};

// Keep the open second separate. Idle flows need no per-second timer.
class Statistics {
    using Second = std::chrono::seconds;
    struct Bucket {
        Second second{};
        Counts counts;
    };
    std::array<Bucket, config::network_statistics_seconds> history_{};
    Counts totals_;
    Bucket current_;

    void advance(Second now) {
        if (now <= current_.second) {
            return;
        }

        totals_.merge(current_.counts);
        const auto index = static_cast<std::size_t>(current_.second.count()) % history_.size();
        history_[index] = current_;
        current_ = {now, {}};
    }

public:
    explicit Statistics(Deadline start = Clock::now())
        : current_{std::chrono::floor<Second>(start.time_since_epoch()), {}} {}

    void record(bool dropped, Deadline now = Clock::now()) {
        advance(std::chrono::floor<Second>(now.time_since_epoch()));
        auto& count = dropped ? current_.counts.dropped : current_.counts.completed;
        Counts::add(count, 1);
    }

    Snapshot read(Deadline now = Clock::now()) {
        auto second = std::chrono::floor<Second>(now.time_since_epoch());
        advance(second);
        Snapshot snapshot{{}, totals_};
        for (const auto& bucket : history_) {
            if (bucket.second < second && second - bucket.second <= Second{history_.size()}) {
                snapshot.recent.merge(bucket.counts);
            }
        }
        return snapshot;
    }
};
}
