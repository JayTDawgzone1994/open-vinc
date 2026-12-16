#pragma once

#include <vinc/message_bus/message_bus.hpp>
#include <deque>
#include <map>
#include <optional>

namespace vinc::ui::detail {
using MonitorClock = std::chrono::steady_clock;

// Both Bus projections supply the same live counters. Keep the full diagnostic
// record in its original owner instead of constructing a second Publisher list.
inline const auto& counters(const message_bus::PublisherSummary& publisher) {
    return publisher;
}

inline const auto& counters(const message_bus::PublisherDiagnostics& publisher) {
    return publisher.stats;
}

struct RateHistory {
    std::uint64_t epoch = 0;
    struct Sample {
        MonitorClock::time_point time;
        std::uint64_t published;
    };
    std::deque<Sample> samples;
    std::uint64_t collisions = 0;

    std::optional<double> observe(std::uint64_t published, MonitorClock::time_point now) {
        if (!samples.empty() && published < samples.back().published) {
            samples.clear();
        }

        // A detail read just after a page (or a second panel) must not
        // shorten the rate window. Health counters still update on every read.
        if (!samples.empty() && now - samples.back().time < config::ui_topic_sample_interval) {
            return rate();
        }

        samples.push_back({now, published});
        while (samples.size() > 2 && now - samples[1].time >= config::ui_topic_rate_window) {
            samples.pop_front();
        }
        while (samples.size() > config::ui_rate_samples) {
            samples.pop_front();
        }

        return rate();
    }

private:
    std::optional<double> rate() const {
        const auto elapsed = std::chrono::duration<double>(samples.back().time - samples.front().time).count();
        if (elapsed <= 0) {
            return std::nullopt;
        }

        return static_cast<double>(samples.back().published - samples.front().published) / elapsed;
    }
};

struct TopicHistory {
    std::map<std::uint64_t, RateHistory> publishers;
    std::optional<MonitorClock::time_point> problem;
    std::uint64_t lost = 0;
    std::uint64_t oversized = 0;
    bool sampled = false;
    bool read_failed = false;
    bool was_waiting = false;

    void read_result(bool failed, MonitorClock::time_point now) {
        if (failed || read_failed) {
            problem = now;
        }
        read_failed = failed;
    }

    // Returns a display status, never permission to reclaim a reader or kill a module.
    template<class Topic>
    std::string observe(const Topic& topic, MonitorClock::time_point now,
                        std::map<std::uint64_t, std::optional<double>>& rates) {
        rates.clear();
        bool waiting = false;
        bool blocked = false;
        if (sampled && (topic.lost_messages > lost || topic.oversized_messages > oversized)) {
            problem = now;
        }
        lost = topic.lost_messages;
        oversized = topic.oversized_messages;
        bool active = false;
        for (const auto& publisher : topic.publishers) {
            if (!publisher.ring_epoch) {
                publishers.erase(publisher.id);
                rates.emplace(publisher.id, std::nullopt);
                continue;
            }

            active = true;
            auto [entry, added] = publishers.try_emplace(publisher.id);
            auto& history = entry->second;
            // A complete retire/reactivate cycle can occur between two polls.
            // Neither the Publisher ID nor a rising counter proves continuity.
            const bool continuous = !added && history.epoch == publisher.ring_epoch;
            if (!continuous) {
                history = RateHistory{};
                history.epoch = publisher.ring_epoch;
            }
            const auto& stats = counters(publisher);
            if ((continuous && stats.collisions > history.collisions) || stats.current_wait_ns) {
                problem = now;
            }

            history.collisions = stats.collisions;
            rates[publisher.id] = history.observe(stats.published, now);
            waiting = waiting || stats.current_wait_ns != 0;
            blocked = blocked || stats.current_wait_ns >=
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(config::ui_topic_red_wait).count());
        }

        std::erase_if(publishers, [&](const auto& entry) {
            return !rates.contains(entry.first);
        });
        if (!active && !topic.publishers.empty()) {
            problem.reset();
            was_waiting = false;
            sampled = false;
            return read_failed ? "red" : "idle";
        }

        if (was_waiting && !waiting) {
            problem = now;
        }
        was_waiting = waiting;
        sampled = true;
        if (read_failed || blocked) {
            return "red";
        }

        if (waiting || (problem && now - *problem < config::ui_topic_recovery)) {
            return "yellow";
        }

        return "green";
    }
};
}
