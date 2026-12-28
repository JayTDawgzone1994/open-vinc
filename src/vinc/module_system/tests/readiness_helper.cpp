#include "dispatch_probe.hpp"
#include <vinc/module/base_module.hpp>
#include <vinc_messages/Frame.hpp>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
using Point = message_bus::detail::testing::DispatchPoint;
using Core = message_bus::detail::SubscriberCore;
using Publisher = message_bus::Publisher<Frame>;
using Subscriber = message_bus::Subscriber<Frame>;

// Count inspected subscriptions, including empty ones. One hot candidate
// must not need another 127 hot Topics to become runnable.
constexpr std::size_t batch_width = config::module_topic_scan_batch_size;
constexpr std::size_t empty_batches = 2;
constexpr auto gate_timeout = 3s;
constexpr auto outer_timeout = gate_timeout * 2;
constexpr std::size_t idle_passes = 3;
constexpr std::uint32_t parallel_workers = 2;
constexpr message_bus::PublisherOptions options{.slots = 4, .max_message_bytes = 8192};

// One Plugin instance per process. Install before starting the pump and
// remove only after all workers have joined.
std::function<void(Point, const Core*)> probe;

void check(bool ok, const char* reason) {
    if (!ok) {
        throw std::runtime_error(reason);
    }
}

template<class T>
T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    return std::move(*result);
}

void publish(Publisher& publisher, std::uint64_t sequence = 1) {
    auto message = make_message<Frame>();
    message->data().sequence = sequence;
    check(take(publisher.push(*message)) == message_bus::PublishStatus::Published, "publication failed");
}

// The first callback writes to both a later candidate and an idle subscription.
// Neither write may expand this pass. The next pass retains registration order.
void verify_serial_boundary(Context& context) {
    auto first = take(context.advertise<Frame>("boundary/first", options));
    auto busy = take(context.advertise<Frame>("boundary/busy", options));
    auto idle = take(context.advertise<Frame>("boundary/idle", options));
    std::vector<std::uint64_t> received;
    auto trigger = take(context.subscribe<Frame>("boundary/first", [&](std::unique_ptr<Frame> message) {
        received.push_back(message->data().sequence.get());
        publish(idle, 4);
        publish(busy, 3);
    }));
    auto record = [&](std::unique_ptr<Frame> message) {
        received.push_back(message->data().sequence.get());
    };
    auto second = take(context.subscribe<Frame>("boundary/busy", record));
    auto third = take(context.subscribe<Frame>("boundary/idle", record));

    check(take(context.pumpOnce()).callbacks == 0, "boundary warmup delivered data");
    publish(first, 1);
    publish(busy, 2);
    auto initial = take(context.pumpOnce());
    check(initial.callbacks == 2 && !initial.lost_messages && received == std::vector<std::uint64_t>{1, 2},
          "callback extended a later subscription's boundary");

    auto next = take(context.pumpOnce());
    check(next.callbacks == 2 && !next.lost_messages && received == std::vector<std::uint64_t>{1, 2, 3, 4},
          "post-boundary delivery missing or out of order");
    check(take(context.pumpOnce()).callbacks == 0, "post-boundary delivery repeated");
}

class ReadinessModule final : public BaseModule<RunMode::Manual> {
    std::string mode_;
    std::optional<Publisher> hot_;
    std::optional<Publisher> peer_;
    std::vector<Subscriber> subscriptions_;
    const Core* first_ = nullptr;
    const Core* tail_ = nullptr;
    const Core* batch_end_ = nullptr;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::size_t checks_ = 0;
    std::unordered_set<const Core*> idle_captures_;
    std::size_t inspected_ = 0;
    bool armed_ = false;
    bool missed_wake_ = false;
    bool rechecked_ = false;
    bool published_ = false;
    bool gate_passed_ = false;
    bool tail_checked_ = false;
    bool holding_ = false;
    bool peer_seen_ = false;
    bool primed_[2]{};
    bool seen_[2]{};
    const char* failure_ = nullptr;
    bool reported_ = false;
    std::jthread loop_;

    void fail(const char* reason) {
        if (!failure_) {
            failure_ = reason;
        }
        changed_.notify_all();
    }

    // All waits release the test mutex. An assertion on either side releases
    // the other side too, before Host shutdown begins.
    void await(std::unique_lock<std::mutex>& lock, auto ready, const char* reason,
               std::chrono::seconds timeout = gate_timeout) {
        if (!changed_.wait_for(lock, timeout, [&] { return failure_ || ready(); })) {
            fail(reason);
        }
    }

    void observe(Point point, const Core* core) {
        std::unique_lock lock(mutex_);
        if (failure_ || gate_passed_) {
            return;
        }
        if (point == Point::Capture) {
            // Membership installation can enqueue one initial turn per core.
            // Even a single repeatedly scheduled cold core is a regression.
            if (!armed_ && (!idle_captures_.insert(core).second || mode_.ends_with("-serial"))) {
                fail("idle scan kept capturing subscriptions");
            }
            return;
        }

        if ((mode_ == "readiness-scan-handoff" || mode_ == "readiness-missed-parallel") &&
            !message_bus::detail::testing::coalescing_active) {
            return;
        }
        if (mode_ == "readiness-scan-handoff") {
            if (core == batch_end_ && !armed_ && ++checks_ == idle_passes) {
                // The hot source was already checked. Its wake belongs to
                // the next round and must survive crossing a batch boundary.
                armed_ = true;
                changed_.notify_all();
                await(lock, [&] { return published_; }, "publisher did not release handoff gate");
            }
            if (published_ && core == tail_) {
                tail_checked_ = true;
            }
            if (published_ && core == first_) {
                if (!tail_checked_) {
                    fail("a hot source displaced the remainder of the scan");
                    return;
                }
                gate_passed_ = true;
                changed_.notify_all();
            }
            return;
        }

        // In the missed-wake cases publish only after this round has
        // inspected the mapped source and moved on to the empty tail.
        if (missed_wake_ && core == first_ && published_) {
            rechecked_ = true;
        }
        const auto* gate = missed_wake_ ? tail_ : first_;
        if (core == gate && !armed_) {
            ++checks_;
            if (checks_ == idle_passes) {
                armed_ = true;
                changed_.notify_all();
                await(lock, [&] { return published_; }, "publisher did not release scan");
            }
        }
        if (armed_ && mode_ == "readiness-early") {
            ++inspected_;
            if (core == tail_) {
                if (inspected_ != batch_width + 1) {
                    fail("unexpected check count before the second scan batch");
                    return;
                }
                await(lock, [&] { return seen_[0]; }, "first callback still waiting for the tail scan");
                gate_passed_ = !failure_;
                changed_.notify_all();
            }
        }
    }

    void receive(std::size_t index, std::unique_ptr<Frame> message) {
        std::unique_lock lock(mutex_);
        if (mode_ == "readiness-same-topic" && !primed_[index] && message->data().sequence.get() == 0) {
            primed_[index] = true;
            changed_.notify_all();
            return;
        }
        if (missed_wake_ && !rechecked_) {
            fail("missed publication delivered without a later scan");
            return;
        }
        if (seen_[index] || message->data().sequence.get() != 1) {
            fail("duplicate or incorrect delivery");
            return;
        }
        if (holding_) {
            fail("same Topic callbacks overlapped");
            return;
        }
        seen_[index] = true;
        changed_.notify_all();
        if (mode_ == "readiness-same-topic" && !peer_seen_) {
            holding_ = true;
            await(lock, [&] { return peer_seen_; }, "independent Topic could not advance");
            holding_ = false;
            changed_.notify_all();
        }
    }

    void subscribe_topics() {
        hot_.emplace(take(context.advertise<Frame>("ready/hot", options)));
        if (mode_ == "readiness-tail") {
            // The only candidate is in a partial batch after two empty batches.
            subscribe_idle(empty_batches * batch_width);
        }
        subscriptions_.push_back(take(context.subscribe<Frame>("ready/hot", [this](auto message) {
            receive(0, std::move(message));
        })));
        const bool same = mode_ == "readiness-same-topic";
        if (mode_ != "readiness-tail") {
            const bool segmented = same || mode_ == "readiness-early" || mode_ == "readiness-scan-handoff";
            const auto last = segmented ? batch_width : 1;
            subscribe_idle(same ? last - 1 : last);
        }
        if (same) {
            subscriptions_.push_back(take(context.subscribe<Frame>("ready/hot", [this](auto message) {
                receive(1, std::move(message));
            })));
            peer_.emplace(take(context.advertise<Frame>("ready/peer", options)));
            subscriptions_.push_back(take(context.subscribe<Frame>("ready/peer", [this](auto) {
                std::lock_guard lock(mutex_);
                peer_seen_ = true;
                changed_.notify_all();
            })));
        }

        check(take(context.pumpOnce()).callbacks == 0, "unexpected warmup delivery");
        first_ = message_bus::detail::DispatchAccess::core(subscriptions_.front()).get();
        tail_ = message_bus::detail::DispatchAccess::core(subscriptions_.back()).get();
        if (mode_ == "readiness-scan-handoff") {
            batch_end_ = message_bus::detail::DispatchAccess::core(subscriptions_.at(batch_width - 1)).get();
        }
    }

    void subscribe_idle(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            subscriptions_.push_back(take(context.subscribe<Frame>("ready/cold" + std::to_string(i),
                [](std::unique_ptr<Frame>) { throw std::runtime_error("empty Topic delivered"); })));
        }
    }

    void verify_once() {
        probe = [this](Point point, const Core* core) {
            if (point == Point::Check) {
                ++checks_;
            } else {
                idle_captures_.insert(core);
            }
        };
        const auto idle = take(context.pumpOnce());
        probe = {};
        check(!idle.callbacks && !idle.lost_messages && idle_captures_.empty() && checks_ == subscriptions_.size(),
              "pumpOnce must check both mapped and sourceless subscriptions without capturing");
        publish(*hot_);
        check(take(context.pumpOnce()).callbacks == 1 && seen_[0], "first post-idle delivery missing");
    }

    void start_loop(bool same) {
        if (same) {
            // Both subscriptions must drain an initial publication. The next
            // publication then exercises a rescan, not just job installation.
            publish(*hot_, 0);
        } else {
            probe = [this](Point point, const Core* core) { observe(point, core); };
        }
        const auto workers = mode_.ends_with("-serial") ? 0u : parallel_workers;
        loop_ = std::jthread([this, workers] {
            auto result = context.pumpLoop({.topic_workers = workers});
            if (!result) {
                std::lock_guard lock(mutex_);
                std::cerr << error_to_string(result.error()) << std::endl;
                fail("pumpLoop failed");
            }
        });
    }

    void verify_loop() {
        const bool same = mode_ == "readiness-same-topic";
        missed_wake_ = mode_.starts_with("readiness-missed-");
        start_loop(same);
        std::unique_lock lock(mutex_);
        if (same) {
            await(lock, [&] { return primed_[0] && primed_[1]; }, "same-topic warmup incomplete");
        } else {
            await(lock, [&] { return armed_; }, "no steady readiness scan");
        }
        if (failure_) {
            return;
        }

        lock.unlock();
        auto& drop_wake = message_bus::detail::testing::drop_next_publication_wake;
        // The early case measures ordinary batch submission in isolation.
        drop_wake = missed_wake_ || mode_ == "readiness-early";
        publish(*hot_);
        check(!drop_wake, "publication missed the notification probe");
        lock.lock();
        published_ = true;
        changed_.notify_all();
        if (same) {
            await(lock, [&] { return holding_; }, "first same-topic callback did not start");
            if (failure_) {
                return;
            }
            lock.unlock();
            publish(*peer_);
            lock.lock();
            await(lock, [&] { return seen_[0] && seen_[1] && peer_seen_ && !holding_; },
                  "missing same-topic or peer callback");
        } else if (mode_ == "readiness-early" || mode_ == "readiness-scan-handoff") {
            await(lock, [&] { return gate_passed_ && seen_[0]; }, "tail gate did not complete", outer_timeout);
        } else {
            await(lock, [&] { return seen_[0]; }, "post-idle delivery missing");
        }
    }

public:
    ReadinessModule() : BaseModule("contextNode") {}
    Result<void> on_start(const std::vector<std::string>& args) override {
        mode_ = args.at(0);
        return {};
    }
    Result<void> main() override {
        try {
            if (mode_ == "readiness-boundary") {
                verify_serial_boundary(context);
                return {};
            }

            subscribe_topics();
            if (mode_ == "readiness-once") {
                verify_once();
            } else {
                verify_loop();
            }
        } catch (const std::exception& error) {
            std::lock_guard lock(mutex_);
            reported_ = true;
            fail("readiness fixture failed");
            std::cerr << mode_ << " " << error.what() << std::endl;
            throw;
        }

        std::lock_guard lock(mutex_);
        if (failure_) {
            reported_ = true;
            std::cerr << failure_ << std::endl;
            return std::unexpected(Error{module_system::ErrorCode::HookFailed,
                                         module_system::ErrorOperation::MainHook});
        }
        return {};
    }
    Result<void> on_stop() override {
        if (loop_.joinable()) {
            loop_.join();
        }
        probe = {};
        std::cout << mode_ << " checks=" << checks_ << " idle_cores_captured=" << idle_captures_.size()
                  << " inspected=" << inspected_ << " gate=" << gate_passed_ << " rechecked=" << rechecked_
                  << " seen=" << seen_[0] << "," << seen_[1] << " peer=" << peer_seen_ << std::endl;
        if (failure_ && !reported_) {
            std::cerr << failure_ << std::endl;
            return std::unexpected(Error{module_system::ErrorCode::CleanupFailed,
                                         module_system::ErrorOperation::StopHook});
        }
        return {};
    }
    Result<vinc::CommandReply> module_interface(std::vector<std::string>) override {
        return 0;
    }
};
}

namespace vinc::message_bus::detail::testing {
void before_dispatch(DispatchPoint point, const SubscriberCore* core) {
    if (probe) {
        probe(point, core);
    }
}
}

REGISTER_MODULE(ReadinessModule, "contextTest")
