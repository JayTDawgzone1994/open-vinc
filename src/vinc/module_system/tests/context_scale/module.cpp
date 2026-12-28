// Installed-SDK probe. Sender and receiver run in separate Module processes.
// File gates coordinate phases only. Every measured payload travels over the Bus.
#include <vinc/vinc.hpp>
#include <vinc_messages/ScaleSample.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <Windows.h>
#include <Psapi.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach.h>
#endif
#endif

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Sample = vinc::ScaleSample;
using Publisher = vinc::message_bus::Publisher<Sample>;
using Subscriber = vinc::message_bus::Subscriber<Sample>;
namespace fs = std::filesystem;
constexpr std::size_t sparse_count = 10;
constexpr std::size_t sparse_rounds = 100;
constexpr std::size_t sparse_samples = 1 + sparse_rounds; // Includes the warm-up.
constexpr auto period = 20ms;
constexpr auto idle_window = 2s;
constexpr auto settle = 500ms;
constexpr auto gate_deadline = 90s;
constexpr auto poll_interval = 10ms;
constexpr auto slow_deadline = 4s;
constexpr std::uint32_t slots = 8;
constexpr std::uint64_t slot_bytes = 1024;
constexpr std::size_t full_rounds = 4;
constexpr std::size_t burst = 256;
constexpr std::size_t max_topics = 4000;
constexpr std::size_t demand_topics = 142;
constexpr std::size_t demand_cycles = 2;
constexpr std::size_t samples_per_cycle = 1 + full_rounds;
constexpr std::uint64_t counter_bytes = 8; // One Bus shared word per active Topic.

void check(bool ok, const char* reason) {
    if (!ok) {
        throw std::runtime_error(reason);
    }
}

template<class T>
auto take(vinc::Result<T> result) {
    if (!result) {
        throw std::runtime_error(vinc::error_to_string(result.error()));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

std::uint64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

struct Usage {
    double cpu_ms;
    std::uint64_t rss;
    std::size_t handles;
};

Usage usage() {
#ifdef _WIN32
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    PROCESS_MEMORY_COUNTERS memory{};
    DWORD handles{};
    auto process = GetCurrentProcess();
    check(GetProcessTimes(process, &created, &exited, &kernel, &user) &&
          GetProcessMemoryInfo(process, &memory, sizeof(memory)) &&
          GetProcessHandleCount(process, &handles), "process accounting");
    const auto ticks = [](FILETIME time) {
        return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
    };
    return {static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0, memory.WorkingSetSize, handles};
#else
    rusage measured{};
    check(getrusage(RUSAGE_SELF, &measured) == 0, "getrusage");
    const auto cpu = 1000.0 * (measured.ru_utime.tv_sec + measured.ru_stime.tv_sec)
        + (measured.ru_utime.tv_usec + measured.ru_stime.tv_usec) / 1000.0;
#ifdef __APPLE__
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    // task_info accepts an integer buffer, sized in natural_t units by the Mach ABI.
    check(task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                    &count) == KERN_SUCCESS, "task_info");
    const int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    check(bytes > 0, "descriptor buffer");
    // Keep the byte count passed to libproc within the allocated array.
    const auto entries = (static_cast<std::size_t>(bytes) + sizeof(proc_fdinfo) - 1) / sizeof(proc_fdinfo);
    std::vector<proc_fdinfo> fds(entries);
    const int used = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds.data(), bytes);
    check(used > 0, "descriptor list");
    return {cpu, info.resident_size, static_cast<std::size_t>(used) / sizeof(proc_fdinfo)};
#else
    std::uint64_t total{};
    std::uint64_t pages{};
    check(bool(std::ifstream("/proc/self/statm") >> total >> pages), "resident pages");
    const auto count = std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator{});
    // Exclude the directory descriptor used by the measurement itself.
    return {cpu, pages * sysconf(_SC_PAGESIZE), static_cast<std::size_t>(count - 1)};
#endif
#endif
}

std::string topic(std::size_t index) {
    return "scale/" + std::to_string(index);
}

struct Window {
    Usage start = usage();
    std::uint64_t time = now_ns();
};

struct Reading {
    std::uint64_t sent;
    std::uint64_t arrived;
};

// One writer per Topic in each process. Keep both timelines even when the
// reader misses a sequence. No file I/O or allocation on the measured path.
struct SparseTrace {
    struct Event {
        std::uint64_t sent;
        std::uint64_t observed;
    };
    std::array<std::array<std::optional<Event>, sparse_samples>, sparse_count> events{};

    void save(const fs::path& output, bool writer) const {
        std::ofstream file(output / (writer ? "sparse_writer.csv" : "sparse_reader.csv"));
        file << "topic,sequence,sent_ns," << (writer ? "returned_ns" : "arrived_ns") << '\n';
        for (std::size_t index = 0; index < events.size(); ++index) {
            for (std::size_t slot = 0; slot < sparse_samples; ++slot) {
                const auto& event = events[index][slot];
                if (event) {
                    file << index << ',' << slot + 1 << ',' << event->sent << ',' << event->observed << '\n';
                }
            }
        }
        file.close();
        if (!file) {
            std::cerr << "Cannot save sparse timeline" << std::endl;
        }
    }
};
}

class ContextScale final : public vinc::BaseModule<vinc::RunMode::Manual> {
    fs::path output_;
    std::size_t count_ = 0;
    std::uint32_t workers_ = 0;
    std::ofstream report_;
    std::thread pump_;
    vinc::Result<void> pump_result_;
    std::atomic<bool> stopped_ = false;
    std::atomic<std::size_t> deliveries_ = 0;
    std::size_t expected_ = 0;
    std::atomic<bool> holding_ = false;
    std::atomic<bool> cold_progress_ = false;
    std::vector<std::vector<Reading>> readings_;
    std::vector<std::uint64_t> last_;
    std::vector<std::optional<std::uint64_t>> final_losses_;
    SparseTrace sparse_trace_;
    bool sample_stats_ = false;
    std::string placement_;
    std::size_t scans_ = 0;
    std::vector<Subscriber> subscribers_;
    std::vector<Publisher> publishers_;

    void signal(const std::string& gate) {
        std::ofstream file(output_ / gate);
        check(file.good(), "cannot signal phase");
    }

    void wait_for(const std::string& gate, Clock::duration limit = gate_deadline) {
        const auto deadline = Clock::now() + limit;
        while (!fs::exists(output_ / gate)) {
            if (stopped_) {
                throw std::runtime_error("pump stopped before " + gate);
            }
            if (!context.living()) {
                throw std::runtime_error("stop requested before " + gate);
            }
            if (fs::exists(output_ / "failed")) {
                throw std::runtime_error("peer failed before " + gate);
            }
            if (Clock::now() >= deadline) {
                throw std::runtime_error("timeout waiting for " + gate);
            }
            std::this_thread::sleep_for(poll_interval);
        }
    }

    void report(const char* phase, const Window& window, std::vector<double> samples = {},
                double span_ms = 0, std::uint64_t lost = 0, std::uint64_t collisions = 0) {
        const auto elapsed = now_ns() - window.time;
        const auto current = usage();
        std::sort(samples.begin(), samples.end());
        const auto percentile = [&](std::size_t rank) {
            if (samples.empty()) {
                return 0.0;
            }
            return samples[(samples.size() * rank + 99) / 100 - 1];
        };
        report_ << phase << ',' << elapsed / 1e6 << ',' << current.cpu_ms - window.start.cpu_ms
                << ',' << current.rss << ',' << current.handles << ',' << samples.size() << ','
                << span_ms << ',' << percentile(50) << ',' << percentile(95) << ',' << percentile(99)
                << ',' << lost << ',' << collisions << ',' << cold_progress_.load() << std::endl;
        check(report_.good(), "report write");
    }

    bool demand_ = false;
    bool lazy_ = false;
    std::vector<std::uint64_t> identities_;

    // The probe takes a stable cut only after both actors have stopped changing
    // registrations. The runner checks the independent OS and journal snapshots.
    void audit(const std::string& phase, std::size_t readers, std::size_t count, std::size_t sent) {
        std::string cursor;
        std::uint64_t bytes = 0;
        std::size_t active = 0;
        std::size_t pages = 0;
        std::string previous;
        std::size_t seen = 0;
        do {
            const auto page = take(context.inspect_topics(cursor));
            ++pages;
            for (const auto& row : page.topics) {
                check(previous < row.name, "nonmonotone Topic page");
                previous = row.name;
                if (!row.name.starts_with("scale/")) {
                    continue;
                }

                const auto index = std::stoul(row.name.substr(6));
                check(index < count && row.name == topic(index), "unexpected Topic");
                check(row.schema == Sample::schema().hash && row.publishers.size() == 1, "schema or source count");
                check(row.subscribers == (index < readers ? 1u : 0u), "wrong Reader count");
                const auto& publisher = row.publishers.front();
                auto& id = identities_.at(index);
                if (!id) {
                    id = publisher.id;
                }
                check(id && publisher.id == id && publisher.name == "scaleWriter", "identity changed");
                const bool allocated = !lazy_ || index < readers;
                check((publisher.ring_epoch != 0) == allocated, "wrong ring epoch");
                check((publisher.stats.shared_bytes != 0) == allocated, "wrong ring allocation");
                if (allocated) {
                    ++active;
                    bytes += publisher.stats.shared_bytes + counter_bytes;
                }
                if (index < readers) {
                    check(publisher.stats.published == sent && row.lost_messages == 0, "ring counts");
                }
                ++seen;
            }
            check(page.next.empty() || page.next > cursor, "stuck cursor");
            cursor = page.next;
        } while (!cursor.empty());
        check(seen == count, "incomplete discovery");
        std::ofstream snapshot(output_ / (phase + ".snapshot"));
        snapshot << seen << ' ' << active << ' ' << bytes << ' ' << pages << '\n';
        snapshot.close();
        check(snapshot.good(), "snapshot write");
        signal(phase + ".check");
        wait_for(phase + ".checked");
        report(phase.c_str(), Window{});
    }

    void wait_hint(std::size_t index, bool wanted) {
        const auto deadline = Clock::now() + gate_deadline;
        while (publishers_[index].has_subscribers() != wanted) {
            check(context.living() && Clock::now() < deadline, "subscriber hint timeout");
            // This bounded cold-start probe polls the publisher hint. A timed
            // sleep here can dominate the measurement on a coarse timer.
            std::this_thread::yield();
        }
    }

    void demand_writer() {
        namespace bus = vinc::message_bus;
        identities_.resize(count_);
        wait_for("reader-ready");
        audit("baseline", 0, 0, 0);
        auto message = vinc::make_message<Sample>();
        const Window registration;
        for (std::size_t index = 0; index < count_; ++index) {
            bus::PublisherOptions options{.slots = slots, .max_message_bytes = slot_bytes};
            if (lazy_) {
                options.allocation = bus::Allocation::Lazy;
            }
            auto publisher = take(context.advertise<Sample>(topic(index), options));
            if (lazy_) {
                check(take(publisher.push(*message)) == bus::PublishStatus::NoSubscribers, "idle push");
            }
            publishers_.push_back(std::move(publisher));
        }
        report("registration", registration);
        audit("registered", 0, count_, 0);
        for (std::size_t cycle = 0; cycle < demand_cycles; ++cycle) {
            const auto suffix = std::to_string(cycle);
            const auto push = [&](std::size_t index, std::size_t sequence) {
                message->data().source = index;
                message->data().sequence = cycle * samples_per_cycle + sequence;
                message->data().sent_ns = now_ns();
                return take(publishers_[index].push(*message));
            };
            const Window first;
            signal("begin" + suffix);
            for (std::size_t i = 0; i < demand_topics; ++i) {
                wait_hint(i, true);
                const auto deadline = Clock::now() + gate_deadline;
                while (push(i, 1) != bus::PublishStatus::Published) {
                    check(context.living() && Clock::now() < deadline, "activation timeout");
                    std::this_thread::yield();
                }
            }
            report(("activation" + suffix).c_str(), first);
            wait_for("cold" + suffix);
            const Window steady;
            std::vector<double> costs;
            costs.reserve(demand_topics * full_rounds);
            for (std::size_t round = 0; round < full_rounds; ++round) {
                for (std::size_t i = 0; i < demand_topics; ++i) {
                    const auto before = now_ns();
                    check(push(i, round + 2) == bus::PublishStatus::Published, "steady push");
                    costs.push_back((now_ns() - before) / 1000.0);
                }
            }
            report(("push" + suffix).c_str(), steady, std::move(costs));
            wait_for("delivered" + suffix);
            const auto published = lazy_ ? samples_per_cycle : (cycle + 1) * samples_per_cycle;
            audit("active" + suffix, demand_topics, count_, published);
            signal("release" + suffix);
            wait_for("released" + suffix);
            for (std::size_t i = 0; i < demand_topics; ++i) {
                wait_hint(i, false);
                if (lazy_) {
                    check(take(publishers_[i].push(*message)) == bus::PublishStatus::NoSubscribers, "retired push");
                }
            }
            audit("retired" + suffix, 0, count_, 0);
        }
        const Window closing;
        for (auto& publisher : publishers_) {
            take(publisher.close());
        }
        publishers_.clear();
        report("close", closing);
        audit("closed", 0, 0, 0);
        signal("finish");
    }

    void pump_until(std::size_t expected) {
        const auto deadline = Clock::now() + gate_deadline;
        while (expected_ < expected) {
            check(context.living() && Clock::now() < deadline, "sample timeout");
            take(context.pumpOnce());
            if (expected_ < expected) {
                take(context.waitForWork(deadline));
            }
        }
        check(expected_ == expected, "unexpected delivery");
    }

    void demand_reader() {
        identities_.resize(demand_topics);
        last_.resize(demand_topics);
        signal("reader-ready");
        for (std::size_t cycle = 0; cycle < demand_cycles; ++cycle) {
            const auto suffix = std::to_string(cycle);
            wait_for("begin" + suffix);
            std::vector<double> cold;
            std::vector<double> steady;
            cold.reserve(demand_topics);
            steady.reserve(demand_topics * full_rounds);
            const Window activation;
            expected_ = 0;
            for (std::size_t i = 0; i < demand_topics; ++i) {
                const auto start = now_ns();
                // Only the Manual main thread pumps. All callbacks are closed
                // before advancing the cycle. No borrowed message survives it.
                subscribers_.push_back(take(context.subscribe<Sample>(topic(i),
                    [this, i, start, cycle, &cold, &steady](std::unique_ptr<Sample> message) {
                        const auto now = now_ns();
                        const auto sent = message->data().sent_ns.get();
                        auto& id = identities_[i];
                        if (!id) {
                            id = message->publisher_instance();
                        }
                        check(id && message->publisher_instance() == id && message->publisher_name() == "scaleWriter",
                              "wrong publisher");
                        const auto sequence = ++last_[i];
                        check(message->data().source.get() == i && message->data().sequence.get() == sequence &&
                              message->get_topic_count() == sequence && sent <= now, "payload, order or logical count");
                        if (sequence == cycle * samples_per_cycle + 1) {
                            cold.push_back((now - start) / 1000.0);
                        } else {
                            steady.push_back((now - sent) / 1000.0);
                        }
                        ++expected_;
                    }, {.start = vinc::message_bus::StartPosition::NewOnly})));
                pump_until(i + 1);
            }
            check(cold.size() == demand_topics, "missing first samples");
            report(("cold" + suffix).c_str(), activation, std::move(cold));
            // In the large case the runner caps the Bus at exactly the bytes
            // observed with 142 Eager rings. No other source may be evicted.
            if (lazy_ && count_ > demand_topics) {
                auto extra = context.subscribe<Sample>(topic(demand_topics));
                check(!extra, "activation exceeded calibrated budget");
                const vinc::Error expected{vinc::message_bus::ErrorCode::ResourceExhausted,
                                           vinc::message_bus::ErrorOperation::Subscribe};
                const auto causes = extra.error().causes();
                check(!causes.empty() && causes.back() == expected.record(), "unexpected admission failure");
            }
            const Window delivery;
            signal("cold" + suffix);
            pump_until(demand_topics * samples_per_cycle);
            check(steady.size() == demand_topics * full_rounds, "missing steady samples");
            report(("delivery" + suffix).c_str(), delivery, std::move(steady));
            signal("delivered" + suffix);
            wait_for("release" + suffix);
            const Window closing;
            for (auto& reader : subscribers_) {
                take(reader.close());
            }
            subscribers_.clear();
            report(("released" + suffix).c_str(), closing);
            signal("released" + suffix);
        }
        wait_for("finish");
    }

    void send() {
        std::vector<std::uint64_t> sequence(count_);
        auto message = vinc::make_message<Sample>();
        const auto push = [&](std::size_t index) {
            message->data().source = index;
            message->data().sequence = ++sequence[index];
            const auto sent = now_ns();
            message->data().sent_ns = sent;
            check(take(publishers_[index].push(*message)) == vinc::message_bus::PublishStatus::Published,
                  "publication not accepted");
            if (index < sparse_count && sequence[index] <= sparse_samples) {
                sparse_trace_.events[index][sequence[index] - 1] = SparseTrace::Event{sent, now_ns()};
            }
        };
        wait_for("subscribed");
        const auto add = [&](std::size_t end) {
            while (publishers_.size() < end) {
                publishers_.push_back(take(context.advertise<Sample>(topic(publishers_.size()),
                    {.slots = slots, .max_message_bytes = slot_bytes})));
            }
        };
        const auto initial_sources = placement_.empty() ? sparse_count : count_;
        add(initial_sources);
        for (std::size_t index = 0; index < initial_sources; ++index) {
            push(index);
        }
        wait_for("sparse");
        const Window sparse;
        auto next = Clock::now();
        for (std::size_t round = 0; round < sparse_rounds; ++round) {
            std::this_thread::sleep_until(next);
            for (std::size_t index = 0; index < sparse_count; ++index) {
                push(index);
            }
            next += period;
        }
        report("sparse", sparse);
        wait_for("expand");
        const Window registration;
        add(count_);
        report("expand", registration);
        for (std::size_t index = initial_sources; index < count_; ++index) {
            push(index);
        }
        wait_for("full");
        const Window full;
        for (std::size_t round = 0; round < full_rounds; ++round) {
            for (std::size_t index = 0; index < count_; ++index) {
                push(index);
            }
        }
        report("full", full);
        wait_for("overload");
        push(0);
        wait_for("holding");
        for (std::size_t index = 0; index < burst; ++index) {
            push(0);
        }
        for (std::size_t index = 1; index < sparse_count; ++index) {
            push(index);
        }
        signal("sent");
        wait_for("drained");
        const Window cleanup;
        std::uint64_t collisions = 0;
        for (auto& publisher : publishers_) {
            collisions += publisher.stats().collisions;
            take(publisher.close());
        }
        publishers_.clear();
        report("close", cleanup, {}, 0, 0, collisions);
        signal("closed");
    }

    static constexpr std::uint64_t last_sequence(std::size_t index) {
        // Every Topic gets one warm-up and the full rounds. Only the sparse
        // group also receives the periodic samples and the overload probe.
        constexpr auto common = 1 + full_rounds;
        if (index >= sparse_count) {
            return common;
        }

        constexpr auto probe = common + sparse_rounds + 1;
        return index == 0 ? probe + burst : probe;
    }

    void receive(std::size_t index, std::unique_ptr<Sample> message) {
        const auto arrived = now_ns();
        const auto sequence = message->data().sequence.get();
        const auto sent = message->data().sent_ns.get();
        check(message->publisher_name() == "scaleWriter" && message->data().source.get() == index,
              "delivery identity");
        check(sequence > last_[index] && sent <= arrived, "sequence or clock regression");
        if (index < sparse_count && sequence <= sparse_samples) {
            sparse_trace_.events[index][sequence - 1] = SparseTrace::Event{sent, arrived};
        }
        last_[index] = sequence;
        readings_[index].push_back({sent, arrived});

        constexpr auto slow_sequence = 1 + sparse_rounds + full_rounds + 1;
        if (index == 0 && sequence == slow_sequence) {
            holding_ = true;
            signal("holding");
            wait_for("sent", slow_deadline);
            if (workers_ > 1) {
                const auto deadline = Clock::now() + slow_deadline;
                while (!cold_progress_ && context.living() && Clock::now() < deadline) {
                    std::this_thread::sleep_for(poll_interval);
                }
                check(cold_progress_, "cold callback stalled behind hot Topic");
            }
            holding_ = false;
        } else if (index != 0 && holding_) {
            cold_progress_ = true;
        }

        // Keep the original per-Topic sample as an independent check on
        // snapshots taken by Manual main during concurrent dispatch.
        if (sequence == last_sequence(index)) {
            final_losses_[index] = subscribers_[index].stats().lost_messages;
        }

        // One writer per Topic. The last increment publishes prior callbacks'
        // data. The sender cannot enter the next phase until the receiver signals.
        deliveries_.fetch_add(1, std::memory_order_acq_rel);
    }

    void scan_statistics(bool final) {
        // Only Manual main owns the handles. Finish scanning before close().
        for (std::size_t index = 0; index < subscribers_.size(); ++index) {
            const auto stats = subscribers_[index].stats();
            check(stats.oversized_messages == 0, "unexpected oversized delivery");
            if (final) {
                check(stats.lost_messages == final_losses_[index], "callback and main disagree on loss");
                check(stats.sources.size() == 1, "missing live source before writer shutdown");
            }
            if (!stats.sources.empty()) {
                const auto& source = stats.sources.front();
                check(stats.sources.size() == 1 && source.lost_messages == stats.lost_messages &&
                      source.overwrite_events == stats.overwrite_events, "inconsistent source statistics");
            }
        }
        ++scans_;
    }

    // Sample before notifying the writer of failure. This snapshot may precede
    // the last callback. Only on_stop can inspect the whole reader timeline.
    void save_sparse_stats() const {
        std::ofstream file(output_ / "sparse_stats.csv");
        file << "topic,snapshot_ns,lost,overwrites,oversized,sources\n";
        for (std::size_t index = 0; index < sparse_count; ++index) {
            const auto stats = subscribers_[index].stats();
            file << index << ',' << now_ns() << ',' << stats.lost_messages << ','
                 << stats.overwrite_events << ',' << stats.oversized_messages << ','
                 << stats.sources.size() << '\n';
        }
        file.close();
        if (!file) {
            std::cerr << "Cannot save sparse statistics" << std::endl;
        }
    }

    void collect(std::size_t begin, std::size_t end, std::size_t each, const char* phase = nullptr,
                 const Window* window = nullptr) {
        const auto count = (end - begin) * each;
        expected_ += count;
        const auto deadline = Clock::now() + gate_deadline;
        while (deliveries_.load() < expected_) {
            const bool timed_out = Clock::now() >= deadline;
            const bool peer_failed = fs::exists(output_ / "failed");
            if (timed_out || peer_failed || stopped_ || !context.living()) {
                std::cerr << "phase=" << (phase ? phase : "warmup")
                          << " delivered=" << deliveries_.load() << "/" << expected_
                          << " timeout=" << timed_out << " stopped=" << stopped_.load()
                          << " peer_failed=" << peer_failed << std::endl;
                if (phase && std::string_view(phase) == "sparse") {
                    save_sparse_stats();
                }
                throw std::runtime_error("delivery interrupted");
            }

            if (sample_stats_) {
                scan_statistics(false);
            }
            std::this_thread::sleep_for(poll_interval);
        }
        check(deliveries_ == expected_, "unexpected callback count");
        std::vector<double> samples;
        std::uint64_t first = UINT64_MAX;
        std::uint64_t last = 0;
        for (std::size_t index = begin; index < end; ++index) {
            const auto& data = readings_[index];
            check(data.size() == each, "per-Topic callback count");
            for (const auto& reading : data) {
                first = (std::min)(first, reading.sent);
                last = (std::max)(last, reading.arrived);
                samples.push_back((reading.arrived - reading.sent) / 1000.0);
            }
            readings_[index].clear();
        }
        if (phase) {
            report(phase, *window, std::move(samples), (last - first) / 1e6);
        }
    }

    void verify_overload() {
        const Window hot;
        signal("overload");
        // Do not count the burst until the gated callback owns the first sample.
        const auto deadline = Clock::now() + gate_deadline;
        expected_ += slots + sparse_count;
        while (deliveries_ < expected_) {
            check(context.living() && !stopped_ && Clock::now() < deadline && !fs::exists(output_ / "failed"),
                  "overload timeout");
            std::this_thread::sleep_for(poll_interval);
        }
        check(deliveries_ == expected_ && readings_[0].size() == slots + 1, "hot delivery count");
        check(last_[0] == last_sequence(0), "missing latest hot sample");
        for (std::size_t index = 1; index < sparse_count; ++index) {
            check(readings_[index].size() == 1, "missing cold delivery");
        }
        std::uint64_t lost = 0;
        for (const auto& snapshot : final_losses_) {
            check(snapshot.has_value(), "missing final Subscriber statistics");
            lost += *snapshot;
        }
        check(lost == burst - slots, "unexpected aggregate loss");
        if (sample_stats_) {
            check(scans_ != 0, "no sampling during delivery");
            scan_statistics(true);
            std::cout << "subscriber_scans=" << scans_ << " topics=" << count_ << " lost=" << lost << std::endl;
        }
        report("overload", hot, {}, 0, lost);
        signal("drained");
    }

    // Move the ten active Topics within registration order only. Source IDs,
    // send order and per-Topic statistics must stay comparable across runs.
    std::size_t active_position(std::size_t index) const {
        if (placement_ == "middle") {
            return (count_ - sparse_count) / 2 + index;
        }
        if (placement_ == "tail") {
            return count_ - sparse_count + index;
        }
        if (placement_ == "spread") {
            return index * (count_ - 1) / (sparse_count - 1);
        }
        return index;
    }

    void listen() {
        readings_.resize(count_);
        last_.resize(count_);
        final_losses_.resize(count_);
        std::vector<std::size_t> order(count_);
        std::iota(order.begin(), order.end(), std::size_t{0});
        for (std::size_t index = 0; index < sparse_count; ++index) {
            std::swap(order[index], order[active_position(index)]);
        }
        const Window registration;
        for (const auto index : order) {
            readings_[index].reserve(index < sparse_count ? sparse_rounds : full_rounds);
            subscribers_.push_back(take(context.subscribe<Sample>(topic(index),
                [this, index](std::unique_ptr<Sample> value) {
                    receive(index, std::move(value));
                })));
        }
        // Restore lookup by Topic ID before the pump can invoke any callback.
        for (std::size_t remaining = sparse_count; remaining > 0; --remaining) {
            const auto index = remaining - 1;
            std::swap(subscribers_[index], subscribers_[active_position(index)]);
        }
        report("subscribe", registration);
        pump_ = std::thread([this] {
            pump_result_ = context.pumpLoop({.topic_workers = workers_});
            if (!pump_result_) {
                std::cerr << "pumpLoop failed: " << vinc::error_to_string(pump_result_.error()) << std::endl;
            }
            stopped_ = true;
        });
        std::this_thread::sleep_for(settle);
        const Window idle;
        std::this_thread::sleep_for(idle_window);
        report("idle", idle);
        signal("subscribed");

        const auto initial_sources = placement_.empty() ? sparse_count : count_;
        collect(0, initial_sources, 1);
        const Window sparse;
        signal("sparse");
        collect(0, sparse_count, sparse_rounds, "sparse", &sparse);
        save_sparse_stats();
        signal("expand");
        if (initial_sources < count_) {
            collect(initial_sources, count_, 1);
        }
        const Window full;
        signal("full");
        collect(0, count_, full_rounds, "full", &full);
        verify_overload();
        wait_for("closed");
        const Window cleanup;
        for (auto& subscriber : subscribers_) {
            take(subscriber.close());
        }
        subscribers_.clear();
        report("close", cleanup);
        std::this_thread::sleep_for(settle);
        report("settled", Window{});
    }

public:
    vinc::Result<std::string> on_name(std::vector<std::string>& args) override {
        check(args.size() == 5 || args.size() == 6,
              "expected name count workers output [eager|lazy|sample|front|middle|tail|spread]");
        return args[1];
    }

    vinc::Result<void> on_start(const std::vector<std::string>& args) override {
        count_ = std::stoul(args.at(2));
        workers_ = static_cast<std::uint32_t>(std::stoul(args.at(3)));
        output_ = take(vinc::osal::path_from_utf8(args.at(4)));
        sample_stats_ = args.size() == 6 && args[5] == "sample";
        demand_ = args.size() == 6 && (args[5] == "eager" || args[5] == "lazy");
        if (demand_) {
            lazy_ = args[5] == "lazy";
            check(count_ >= demand_topics && workers_ == 0, "demand probe uses serial pump");
        } else if (args.size() == 6 && !sample_stats_) {
            placement_ = args[5];
            check(placement_ == "front" || placement_ == "middle" ||
                  placement_ == "tail" || placement_ == "spread", "active placement");
        }
        check(count_ > sparse_count && count_ <= max_topics, "fixture size");
        report_.open(output_ / (get_module_name() + ".csv"));
        report_ << "phase,wall_ms,cpu_ms,rss_bytes,handles,samples,span_ms,p50_us,p95_us,p99_us,"
                   "lost,collisions,cold_progress\n";
        report("start", Window{});
        return {};
    }

    vinc::Result<void> main() override {
        try {
            if (demand_) {
                if (get_module_name() == "scaleWriter") {
                    demand_writer();
                } else {
                    demand_reader();
                }
            } else if (get_module_name() == "scaleWriter") {
                send();
            } else {
                listen();
            }
        } catch (const std::exception& error) {
            std::cerr << get_module_name() << " failed: " << error.what() << std::endl;
            signal("failed");
            throw;
        }
        return {};
    }

    vinc::Result<void> on_stop() override {
        if (pump_.joinable()) {
            pump_.join();
        }
        if (!demand_) {
            sparse_trace_.save(output_, get_module_name() == "scaleWriter");
        }
        if (pump_result_) {
            signal(get_module_name() + ".done");
        } else {
            signal("failed");
        }
        return pump_result_;
    }

    vinc::Result<vinc::CommandReply> module_interface(std::vector<std::string>) override {
        return 0;
    }
};
REGISTER_MODULE(ContextScale, "ContextScale")
