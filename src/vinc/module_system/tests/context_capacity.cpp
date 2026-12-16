// Run through the normal Plugin entry and central Bus. Keep the historical
// cutoff independent of config so a change to the product limit is observable.
#include <vinc/module/detail/context_image_access.hpp>
#include <vinc_messages/Frame.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Images = detail::ContextImageAccess;
using Delivery = message_bus::detail::ImageDelivery;
constexpr auto delivery_timeout = 3s;
constexpr std::size_t baseline = 256;
constexpr std::array<std::size_t, 3> loads{baseline, 1024, 4000};
constexpr std::size_t empty_rounds = 100;
constexpr std::uint32_t slots = 4;
constexpr std::uint64_t payload_bytes = 8192;

void check(bool ok, const char* reason) {
    if (!ok) {
        throw std::runtime_error(reason);
    }
}

template<class T>
auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

auto microseconds_since(Deadline start) {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
}

std::string topic(std::size_t index) {
    return "capacity/" + std::to_string(index);
}

void verify_count(Context& context, std::size_t index, std::size_t count) {
    const auto endpoints = take(context.subscribers_info(topic(index)));
    check(endpoints.size() == count, "unexpected central endpoint count");
    if (count) {
        check(endpoints.front().module_name == "contextNode", "unexpected subscriber identity");
    }
}

void publish(message_bus::Publisher<Frame>& publisher, std::size_t index) {
    auto message = make_message<Frame>();
    message->data().sequence = index;
    check(take(publisher.push(*message)) == message_bus::PublishStatus::Published, "publication failed");
}

// Passing a prvalue constructs the parameter in place. Its first move into
// the callback capture happens only after Bus admission and notification setup.
struct CaptureFailure {};

struct RejectCapture {
    Context& context;
    std::size_t index;

    RejectCapture(Context& owner, std::size_t topic_index) : context(owner), index(topic_index) {}
    RejectCapture(const RejectCapture&) = default;
    RejectCapture(RejectCapture&& other) : context(other.context), index(other.index) {
        verify_count(context, index, 1);
        throw CaptureFailure{};
    }
    void operator()(std::unique_ptr<Frame>) const {}
};

struct Reentry {
    Context& context;
    bool completed = false;

    explicit Reentry(Context& owner) : context(owner) {}
};

struct OnRelease {
    // Do not reenter a dying Context if the test unwinds before the sweep.
    std::weak_ptr<Reentry> probe;

    ~OnRelease() {
        if (auto state = probe.lock()) {
            auto nested = state->context.subscribe<Frame>("reentry", [](std::unique_ptr<Frame>) {});
            state->completed = nested && nested->close().has_value();
        }
    }
};

void verify_reclamation(Context& context) {
    constexpr std::size_t rounds = 512;
    constexpr std::size_t stable = 0;
    constexpr std::size_t temporary = 1;
    constexpr std::size_t batch = 64;
    std::size_t deliveries = 0;
    auto publisher = take(context.advertise<Frame>(topic(stable),
        {.slots = slots, .max_message_bytes = payload_bytes}));
    auto retained = take(context.subscribe<Frame>(topic(stable), [&](std::unique_ptr<Frame>) {
        ++deliveries;
    }));
    bool rejected = false;
    try {
        (void)context.subscribe<Frame>(topic(temporary), RejectCapture(context, temporary));
    } catch (const CaptureFailure&) {
        rejected = true;
    }
    check(rejected, "capture failure injection missed");
    verify_count(context, temporary, 0);

    // The registry still has capacity for thousands of entries from the scale
    // case. Retention must track live registrations, not that old high-water mark.
    auto token = std::make_shared<int>(0);
    long peak = 0;
    for (std::size_t index = 0; index < rounds; ++index) {
        auto subscriber = take(context.subscribe<Frame>(topic(temporary),
            [token](std::unique_ptr<Frame>) {}));
        take(subscriber.close());
        peak = (std::max)(peak, token.use_count() - 1);
    }
    constexpr long one_live_plus_next = 2;
    check(peak <= one_live_plus_next, "closed captures grew without a pump");
    verify_count(context, temporary, 0);

    auto state = std::make_shared<Reentry>(context);
    auto release = std::make_shared<OnRelease>();
    release->probe = state;
    auto reentrant = take(context.subscribe<Frame>("release",
        [keep = std::move(release)](std::unique_ptr<Frame>) {}));
    take(reentrant.close());

    std::vector<message_bus::detail::ImageSubscriber> images;
    for (std::size_t index = 0; index < batch; ++index) {
        images.push_back(take(Images::subscribe(context, topic(index + temporary), Frame::schema().hash,
            [token](Delivery) {})));
    }
    check(state->completed, "registration sweep did not permit reentry");
    images.clear();
    verify_count(context, temporary, 0);
    verify_count(context, batch, 0);
    publish(publisher, stable);
    check(take(context.pumpOnce()).callbacks == 1 && deliveries == 1, "lost existing callback after rollback");
    check(token.use_count() == 1, "retired callback still owns a capture after pump");
    take(retained.close());
    take(publisher.close());
    std::cout << "capture_rollback=ok reentry=ok churn=" << rounds << " peak_closed=" << peak
              << " remaining=0 image_clear=" << batch << std::endl;
}

template<class Subscribe>
void measure(Context& context, std::string_view kind, std::size_t target, Subscribe subscribe) {
    using Handle = typename decltype(subscribe(std::size_t{}))::value_type;
    std::vector<Handle> subscribers;
    subscribers.reserve(target);
    const auto start = Clock::now();
    for (std::size_t index = 0; index < target; ++index) {
        auto result = subscribe(index);
        if (!result) {
            std::cout << "capacity kind=" << kind << " requested=" << target
                      << " admitted=" << index << " error=" << error_to_string(result.error()) << std::endl;
            verify_count(context, index, 0);
            throw std::runtime_error(error_to_string(result.error()));
        }

        subscribers.push_back(std::move(*result));
    }
    const auto registration_us = microseconds_since(start);
    check(subscribers.size() == target, "incomplete registration");
    const auto count = subscribers.size();
    const std::array samples{std::size_t{0}, count / 2, count - 1};
    // A pull-only handle shares the Topic but does not consume a callback.
    auto direct = take(context.subscribe<Frame>(topic(count - 1)));
    verify_count(context, count - 1, 2);
    take(direct.close());
    verify_count(context, count - 1, 1);

    const auto empty_start = Clock::now();
    for (std::size_t round = 0; round < empty_rounds; ++round) {
        check(take(context.pumpOnce()).callbacks == 0, "unexpected empty dispatch");
    }
    const auto empty_us = microseconds_since(empty_start);

    for (const auto index : samples) {
        verify_count(context, index, 1);
        auto publisher = take(context.advertise<Frame>(topic(index),
            {.slots = slots, .max_message_bytes = payload_bytes}));
        publish(publisher, index);
        const auto deadline = Clock::now() + delivery_timeout;
        std::size_t delivered = 0;
        while (!delivered && Clock::now() < deadline) {
            delivered = take(context.pumpOnce()).callbacks;
            if (!delivered) {
                take(context.waitForWork(deadline));
            }
        }
        check(delivered == 1, "existing endpoint stopped delivering");
        take(publisher.close());
    }

    // Measure synchronous release and its ACK separately from local registry pruning.
    const auto close_start = Clock::now();
    for (auto& subscriber : subscribers) {
        take(subscriber.close());
    }
    const auto close_us = microseconds_since(close_start);
    check(take(context.pumpOnce()).callbacks == 0, "closed callback ran");
    for (const auto index : samples) {
        verify_count(context, index, 0);
    }
    std::cout << "capacity kind=" << kind << " requested=" << target << " admitted=" << count
              << " register_us=" << registration_us << " empty_rounds=" << empty_rounds
              << " empty_us=" << empty_us << " close_us=" << close_us
              << " samples=" << samples.size() << " cleanup=verified" << std::endl;
}
}

void verify_context_capacity(vinc::Context& context) {
    for (const auto count : loads) {
        measure(context, "typed", count, [&](std::size_t index) {
            return context.subscribe<Frame>(topic(index), [index](std::unique_ptr<Frame> value) {
                check(value->data().sequence.get() == index, "typed sample mismatch");
            });
        });
        measure(context, "image", count, [&](std::size_t index) {
            return Images::subscribe(context, topic(index), Frame::schema().hash, [index](Delivery value) {
                check(value->topic == topic(index) && value->publisher_name == "contextNode",
                      "image identity mismatch");
                auto message = take(Frame::from_bytes(value->image.bytes()));
                check(message->data().sequence.get() == index, "image sample mismatch");
            });
        });
    }
    verify_reclamation(context);
}

// The parent sends the next command only after the previous reply. Commands
// are snapshotted by the Host, so release cannot run in the replacement turn.
void verify_context_turnover(vinc::Context& context, bool same, std::function<int()>& command) {
    constexpr auto gate_timeout = 2s;
    constexpr std::size_t first = 0;
    const auto replacement = same ? first : baseline;
    std::promise<void> release;
    const auto gate = release.get_future().share();
    std::atomic<bool> entered = false;
    std::atomic<bool> exited = false;
    std::atomic<bool> delivered = false;
    bool replaced = false;
    bool signalled = false;
    std::vector<message_bus::Subscriber<Frame>> subscriptions;
    auto publisher = take(context.advertise<Frame>(topic(first),
        {.slots = slots, .max_message_bytes = payload_bytes}));
    subscriptions.push_back(take(context.subscribe<Frame>(topic(first), [&](std::unique_ptr<Frame>) {
        entered = true;
        check(gate.wait_for(gate_timeout) == std::future_status::ready, "handoff timed out");
        exited = true;
    })));
    for (std::size_t index = 1; index < baseline; ++index) {
        subscriptions.push_back(take(context.subscribe<Frame>(topic(index), [](std::unique_ptr<Frame>) {})));
    }

    command = [&] {
        if (!entered) {
            return 0;
        }
        if (!replaced) {
            take(subscriptions.front().close());
            verify_count(context, first, 0);
            subscriptions.front() = take(context.subscribe<Frame>(topic(replacement),
                [&](std::unique_ptr<Frame> value) {
                    check(exited && value->data().sequence.get() == replacement, "replacement ordering");
                    check(!delivered.exchange(true), "duplicate replacement");
                }, {.start = message_bus::StartPosition::NewOnly}));
            verify_count(context, replacement, 1);
            if (!same) {
                take(publisher.close());
                publisher = take(context.advertise<Frame>(topic(replacement),
                    {.slots = slots, .max_message_bytes = payload_bytes}));
            }
            publish(publisher, replacement);
            check(!exited, "old worker escaped before handoff");
            replaced = true;
            return 1;
        }
        if (!signalled) {
            signalled = true;
            release.set_value();
        }
        if (delivered) {
            return 42;
        }
        return 1;
    };

    publish(publisher, first);
    take(context.pumpLoop({.topic_workers = 1}));
    command = {};
    check(replaced && signalled && delivered && exited, "replacement not delivered");
    std::cout << "turnover same=" << same << " parallel=ok delivered=1" << std::endl;
}

namespace {
using Subscription = message_bus::Subscriber<Frame>;
constexpr auto handoff_timeout = 15s;
constexpr auto progress_poll = 1ms;
constexpr std::size_t retained_topic = 0;
constexpr std::size_t switching_topic = 1;
constexpr std::size_t initial_sample = 1;
constexpr std::size_t queued_sample = 2;
constexpr std::size_t replacement_sample = 3;

struct Handoff {
    std::promise<void> entered;
    std::atomic<bool> exited{false};
    std::atomic<bool> replaced{false};
    std::atomic<unsigned> old_calls{0};
    std::atomic<unsigned> new_calls{0};
    std::atomic<std::size_t> progress{0};
};

template<class Ready>
void await_progress(Context& context, Ready ready, const char* reason) {
    const auto deadline = Clock::now() + handoff_timeout;
    while (!ready()) {
        check(context.living() && Clock::now() < deadline, reason);
        std::this_thread::sleep_for(progress_poll);
    }
}

void exercise_handoff(Context& context, std::size_t count, bool clear, bool parallel) {
    const message_bus::PublisherOptions options{slots, payload_bytes};
    auto state = std::make_shared<Handoff>();
    auto stable = take(context.advertise<Frame>(topic(retained_topic), options));
    auto retained = take(context.subscribe<Frame>(topic(retained_topic), [state](std::unique_ptr<Frame> message) {
        check(message->data().sequence.get() == state->progress.load() + 1, "unrelated Topic out of order");
        ++state->progress;
    }));
    auto switching = take(context.advertise<Frame>(topic(switching_topic), options));

    // Retain the gate independently of the vector. Closing the first handle
    // must not wait for the callback or admit the queued second message.
    std::promise<void> release;
    std::vector<Subscription> subscriptions;
    subscriptions.reserve(count);
    subscriptions.push_back(take(context.subscribe<Frame>(topic(switching_topic),
        [state, gate = release.get_future().share()](std::unique_ptr<Frame> message) {
            check(++state->old_calls == 1 && message->data().sequence.get() == initial_sample,
                  "retired callback dispatched again");
            state->entered.set_value();
            check(gate.wait_for(handoff_timeout) == std::future_status::ready, "old callback gate timeout");
            state->exited = true;
        })));
    for (std::size_t index = 1; index < count; ++index) {
        subscriptions.push_back(take(context.subscribe<Frame>(topic(switching_topic + index),
            [](std::unique_ptr<Frame>) { check(false, "unexpected idle delivery"); })));
    }

    // The observer only touches the retained handle and joins before its
    // close. The retiring handles are exclusively owned by this thread.
    std::atomic<std::size_t> scans{0};
    bool consistent = true;
    std::jthread observer([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            const auto snapshot = retained.stats();
            if (snapshot.lost_messages || snapshot.overwrite_events || snapshot.oversized_messages) {
                consistent = false;
                return;
            }
            ++scans;
            std::this_thread::sleep_for(progress_poll);
        }
    });
    publish(stable, initial_sample);
    await_progress(context, [&] { return state->progress == initial_sample && scans.load() != 0; },
                   "initial delivery or sampling stalled");
    publish(switching, initial_sample);
    check(state->entered.get_future().wait_for(handoff_timeout) == std::future_status::ready,
          "old callback did not enter");
    publish(switching, queued_sample);
    publish(stable, queued_sample);
    const auto prior_scans = scans.load();
    if (clear) {
        subscriptions.clear();
    } else {
        take(subscriptions.front().close());
    }

    // No intervening control request may flush clear() for this test.
    // Hand the replacement its own handle before publishing so it can
    // close itself without touching a handle owned by another thread.
    auto self = std::make_shared<std::promise<Subscription>>();
    auto replacement = take(context.subscribe<Frame>(topic(switching_topic),
        [state, self](std::unique_ptr<Frame> message) {
            check(state->exited && ++state->new_calls == 1, "same-topic callback overlap or duplicate");
            check(message->data().sequence.get() == replacement_sample, "replacement replayed old data");
            auto handle = self->get_future();
            check(handle.wait_for(handoff_timeout) == std::future_status::ready, "missing replacement handle");
            take(handle.get().close());
            state->replaced = true;
        }, {.start = message_bus::StartPosition::NewOnly}));
    self->set_value(std::move(replacement));
    verify_count(context, switching_topic, 1);
    publish(switching, replacement_sample);
    if (parallel) {
        await_progress(context, [&] { return state->progress == queued_sample; }, "other worker stalled");
    }
    check(!state->exited && state->new_calls == 0, "replacement ran before handoff");
    release.set_value();
    if (!clear) {
        for (std::size_t i = 1; i < count; ++i) {
            if (i == count / 2) {
                await_progress(context, [&] { return state->progress == queued_sample; }, "close stalled pump");
            }
            take(subscriptions[i].close());
        }
    }
    await_progress(context, [&] { return state->replaced && state->progress == queued_sample; },
                   "replacement or retained Topic stalled");
    verify_count(context, switching_topic, 0);
    verify_count(context, switching_topic + count / 2, 0);
    verify_count(context, switching_topic + count - 1, 0);
    publish(stable, replacement_sample);
    await_progress(context, [&] { return state->progress == replacement_sample && scans.load() > prior_scans; },
                   "pump or sampler failed to resume");
    observer.request_stop();
    observer.join();
    check(consistent && state->old_calls == 1 && state->new_calls == 1, "invalid handoff statistics");
    take(retained.close());
    take(stable.close());
    take(switching.close());
    std::cout << "handoff topics=" << count << " method=" << (clear ? "clear" : "close")
              << " old=1 new=1 retained=" << state->progress << " scans=" << scans << std::endl;
}
}

void verify_subscriber_churn(vinc::Context& context, std::string_view mode, std::function<int()>& command) {
    constexpr std::size_t callback_batch = 141;
    constexpr std::array<std::size_t, 2> scale{1024, 4000};
    constexpr std::uint32_t parallel_workers = 2;
    const bool parallel = mode.starts_with("churn-parallel");
    auto work = std::async(std::launch::async, [&] {
        auto run = [&](std::size_t count) {
            exercise_handoff(context, count, false, parallel);
            exercise_handoff(context, count, true, parallel);
        };
        if (mode.ends_with("-scale")) {
            for (const auto count : scale) {
                run(count);
            }
        } else {
            run(callback_batch);
        }
    }).share();
    // Only the pump coordinator executes this command. Never report success
    // for a ready future that contains a failed assertion.
    command = [&] {
        if (work.wait_for(0s) != std::future_status::ready) {
            return 0;
        }

        try {
            work.get();
        } catch (const std::exception& error) {
            std::cerr << "subscriber churn: " << error.what() << std::endl;
            return -1;
        }
        return 42;
    };
    if (mode.starts_with("churn-once")) {
        while (context.living()) {
            const auto result = take(context.pumpOnce());
            if (!result.stopped && !result.callbacks && !result.commands) {
                take(context.waitForWork());
            }
        }
    } else {
        take(context.pumpLoop({.topic_workers = parallel ? parallel_workers : 0u}));
    }
    command = {};
    work.get();
}

// Explicit cost probe only: holding both sides of 256 rings can exceed
// the descriptor budget of an otherwise supported developer machine.
void verify_active_capacity(vinc::Context& context) {
    constexpr std::size_t sparse = 10;
    constexpr std::size_t rounds = 20;
    constexpr std::size_t burst = slots * 2;
    std::vector<std::size_t> seen(baseline);
    std::vector<message_bus::Publisher<Frame>> publishers;
    std::vector<message_bus::Subscriber<Frame>> subscribers;
    for (std::size_t index = 0; index < baseline; ++index) {
        publishers.push_back(take(context.advertise<Frame>(topic(index),
            {.slots = slots, .max_message_bytes = payload_bytes})));
        subscribers.push_back(take(context.subscribe<Frame>(topic(index),
            [&, index](std::unique_ptr<Frame> value) {
                check(value->data().sequence.get() == index, "wrong active Topic");
                ++seen[index];
            })));
    }

    // Map each ring before measuring. No concurrent writer in this fixture.
    check(take(context.pumpOnce()).callbacks == 0, "nonempty warmup");
    for (const auto active : {std::size_t{0}, sparse, baseline}) {
        std::fill(seen.begin(), seen.end(), 0);
        Clock::duration elapsed{};
        for (std::size_t round = 0; round < rounds; ++round) {
            for (std::size_t index = 0; index < active; ++index) {
                publish(publishers[index], index);
            }
            const auto start = Clock::now();
            auto batch = take(context.pumpOnce());
            elapsed += Clock::now() - start;
            check(batch.callbacks == active && !batch.lost_messages, "active dispatch mismatch");
        }
        for (std::size_t index = 0; index < baseline; ++index) {
            check(seen[index] == (index < active ? rounds : 0), "per-Topic count mismatch");
        }
        std::cout << "mapped=" << baseline << " active=" << active << " rounds=" << rounds
                  << " pump_us=" << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()
                  << " delivered=" << active * rounds << std::endl;
    }

    for (std::size_t index = 0; index < burst; ++index) {
        publish(publishers.front(), 0);
    }
    publish(publishers.back(), baseline - 1);
    const auto batch = take(context.pumpOnce());
    check(batch.callbacks == slots + 1 && seen.back() == rounds + 1 &&
          batch.lost_messages == burst - slots, "hot Topic loss or cold Topic progress mismatch");
    std::cout << "burst=" << burst << " lost=" << batch.lost_messages
              << " cold=1 collisions=" << publishers.front().stats().collisions << std::endl;
    for (auto& subscriber : subscribers) {
        take(subscriber.close());
    }
    for (auto& publisher : publishers) {
        take(publisher.close());
    }
}
