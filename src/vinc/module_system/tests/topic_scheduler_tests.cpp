#include <cstdint>
#include <limits>
#include <system_error>
namespace {
std::uint32_t fail_start_at = (std::numeric_limits<std::uint32_t>::max)();
void topic_scheduler_test_before_start(std::uint32_t index) {
    if (index == fail_start_at) {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    }
}
}
// Compile the production scheduler with a test-only thread-creation checkpoint.
#include "../src/runtime/topic_scheduler.cpp"
#include <array>
#include <atomic>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
using namespace std::string_view_literals;
constexpr auto gate_timeout = 3s;
constexpr std::size_t replacement_count = 1000;
constexpr std::size_t hot_turns = 20;

void check(bool value, const char* reason) {
    if (!value) {
        throw std::runtime_error(reason);
    }
}
template<class T>
void take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}
template<class F>
auto task(F work) {
    return std::make_shared<detail::TopicScheduler::Task>(std::move(work));
}
void wait(std::future<void>& value) {
    check(value.wait_for(gate_timeout) == std::future_status::ready, "controlled checkpoint timed out");
    value.get();
}

void parallel_and_same_topic() {
    std::promise<void> first_entered;
    std::promise<void> second_entered;
    auto first = first_entered.get_future();
    auto second = second_entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<void> replacement_ran;
    auto replacement = replacement_ran.get_future();
    std::atomic<int> active{0};
    std::atomic<int> replacement_runs{0};
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(2));
    take(scheduler.submit("a", task([&]() -> Result<bool> {
        check(active.fetch_add(1) == 0, "same Topic overlapped");
        first_entered.set_value();
        check(released.wait_for(gate_timeout) == std::future_status::ready, "release first Topic");
        active.fetch_sub(1);
        return false;
    })));
    wait(first);
    scheduler.remove("a");
    for (std::size_t index = 0; index < replacement_count; ++index) {
        take(scheduler.submit("a", task([&, index]() -> Result<bool> {
            check(index + 1 == replacement_count, "obsolete replacement dispatched");
            check(active.fetch_add(1) == 0, "replacement bypassed active Topic");
            ++replacement_runs;
            active.fetch_sub(1);
            replacement_ran.set_value();
            return false;
        })));
    }
    take(scheduler.submit("b", task([&]() -> Result<bool> {
        check(active.load() == 1, "different Topics did not overlap");
        check(replacement_runs.load() == 0, "same Topic ran before release");
        second_entered.set_value();
        return false;
    })));
    wait(second);
    release.set_value();
    wait(replacement);
    scheduler.stop();
    check(replacement_runs == 1, "pending metadata must coalesce, not accumulate");
    check(!scheduler.failure(), "parallel scheduler failure");
}

void fairness() {
    std::promise<void> entered;
    auto first = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<void> cold_done;
    auto cold = cold_done.get_future();
    std::promise<void> hot_done;
    auto hot = hot_done.get_future();
    std::atomic<std::size_t> turns{0};
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(1));
    take(scheduler.submit("hot", task([&]() -> Result<bool> {
        const auto turn = ++turns;
        if (turn == 1) {
            entered.set_value();
            check(released.wait_for(gate_timeout) == std::future_status::ready, "release hot Topic");
        }
        if (turn == hot_turns) {
            hot_done.set_value();
            return false;
        }
        return true;
    })));
    wait(first);
    take(scheduler.submit("cold", task([&]() -> Result<bool> {
        check(turns == 1, "hot Topic monopolized worker");
        cold_done.set_value();
        return false;
    })));
    release.set_value();
    wait(cold);
    wait(hot);
    scheduler.stop();
    check(!scheduler.failure(), "fairness scheduler failure");
}

void startup_rollback() {
    detail::TopicScheduler invalid{[] {}};
    auto rejected = invalid.start(config::module_topic_worker_limit + 1);
    check(!rejected && rejected.error().is(module_system::ErrorCode::InvalidArgument), "worker limit");
    fail_start_at = 1;
    detail::TopicScheduler partial{[] {}};
    auto failed = partial.start(2);
    fail_start_at = (std::numeric_limits<std::uint32_t>::max)();
    check(!failed && failed.error().is(module_system::ErrorCode::ThreadFailed), "partial creation failure");
    check(partial.thread_ids().empty(), "failed startup left a joinable worker");
}

void check_stopped(detail::TopicScheduler& scheduler) {
    const auto counts = scheduler.counts();
    check(counts.topics == 0 && counts.ready == 0 && counts.active == 0 && counts.followups == 0,
          "stopped pool retained work");
    check(scheduler.thread_ids().empty(), "stopped pool retained threads");
}

void held_topic_turnover() {
    constexpr std::size_t topics = 4000;
    constexpr std::size_t rescans = 10;
    std::promise<void> entered;
    auto first = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<void> resumed;
    auto completed = resumed.get_future();
    bool returned = false;
    std::size_t runs = 0;
    std::size_t old_runs = 0;
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(1));
    take(scheduler.submit("old", task([&]() -> Result<bool> {
        ++old_runs;
        entered.set_value();
        check(released.wait_for(gate_timeout) == std::future_status::ready, "held callback not released");
        returned = true;
        return true;
    })));
    wait(first);

    // Rehash the index under an active owner and exercise all FIFO unlink cases.
    const auto discard = task([]() -> Result<bool> {
        throw std::runtime_error("retired work ran");
    });
    take(scheduler.submit("discard0", discard));
    std::vector<std::string> names;
    names.reserve(topics);
    for (std::size_t index = 0; index < topics; ++index) {
        names.push_back(std::to_string(index));
        take(scheduler.submit(names.back(), task([&, index]() -> Result<bool> {
            check(runs == index, "queue order or duplicate dispatch");
            ++runs;
            return false;
        })));
        if (index == topics / 2 || index == topics - 1) {
            take(scheduler.submit("discard" + std::to_string(index), discard));
        }
    }
    scheduler.remove("discard0");
    scheduler.remove("discard" + std::to_string(topics / 2));
    scheduler.remove("discard" + std::to_string(topics - 1));
    std::vector<std::string_view> candidates{"old"};
    candidates.insert(candidates.end(), names.begin(), names.end());
    for (std::size_t index = 0; index < rescans; ++index) {
        take(scheduler.rescan(candidates));
    }
    const auto peak = scheduler.counts();
    check(peak.topics == topics + 1 && peak.ready == topics && peak.active == 1 && peak.followups == 1,
          "rescans accumulated ready entries or followups");
    scheduler.remove("old");
    check(scheduler.counts().followups == 0, "obsolete followup retained");
    take(scheduler.submit("new", task([&]() -> Result<bool> {
        check(runs == topics, "different Topic did not follow queued work");
        ++runs;
        return false;
    })));
    take(scheduler.submit("old", task([&]() -> Result<bool> {
        check(returned && runs == topics + 1, "handoff bypassed owner or FIFO");
        resumed.set_value();
        return false;
    })));
    const auto queued = scheduler.counts();
    check(queued.ready == topics + 1 && queued.active == 1 && queued.followups == 1, "replacement queue");
    release.set_value();
    wait(completed);
    scheduler.stop();
    check(!scheduler.failure() && old_runs == 1, "cancelled batch resumed");
    check_stopped(scheduler);
    auto rejected = scheduler.rescan(candidates);
    check(!rejected && rejected.error().is(module_system::ErrorCode::Closing), "rescan after stop");
    std::cout << "scheduler held=" << queued.active << " queued=" << queued.ready
              << " followups=" << peak.followups << " different=ok same=ok remaining=0\n";
}

// One owner yields while the other task requests another scan. Both that
// signal and one arriving just before completion must survive as a single check.
void rescan_during_finish() {
    std::promise<void> entered;
    auto first = entered.get_future();
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> complete;
    auto done = complete.get_future();
    std::size_t turns = 0;
    bool yielded = false;
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(1));
    take(scheduler.submit("batch", task([&]() -> Result<bool> {
        ++turns;
        if (turns == 1) {
            entered.set_value();
            check(gate.wait_for(gate_timeout) == std::future_status::ready, "release finite batch");
            return true;
        }
        check(yielded, "unfinished batch did not yield");
        if (turns == 2) {
            check(scheduler.counts().topics == 1, "removed owner survived its final turn");
            take(scheduler.rescan(std::array{"batch"sv}));
        } else {
            complete.set_value();
        }
        return false;
    })));
    wait(first);
    take(scheduler.submit("peer", task([&]() -> Result<bool> {
        yielded = true;
        scheduler.remove("peer");
        take(scheduler.rescan(std::array{"batch"sv}));
        take(scheduler.rescan(std::array{"batch"sv}));
        const auto pending = scheduler.counts();
        check(pending.ready == 1 && pending.followups == 1, "yielded batch lost its recheck");
        return false;
    })));
    release.set_value();
    wait(done);
    scheduler.stop();
    check(turns == 3 && !scheduler.failure(), "recheck after completion");
    check_stopped(scheduler);
}

void race_completion() {
    // Each completed task authorizes exactly one new request. The coordinator
    // may acquire the mutex on either side of the worker's finish transition.
    constexpr std::size_t rounds = 512;
    std::vector<std::promise<void>> signals(rounds);
    std::atomic<std::size_t> checks = 0;
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(2));
    take(scheduler.submit("race", task([&]() -> Result<bool> {
        const auto index = checks.fetch_add(1);
        check(index < rounds, "unexpected extra check");
        signals[index].set_value();
        return false;
    })));
    for (std::size_t index = 0; index < rounds; ++index) {
        auto signalled = signals[index].get_future();
        wait(signalled);
        if (index + 1 < rounds) {
            take(scheduler.rescan(std::array{"race"sv}));
        }
    }
    scheduler.stop();
    check(checks == rounds && !scheduler.failure(), "lost or duplicated a completion signal");
    check_stopped(scheduler);
}

// One worker makes the barrier an exact cut after both initial turns.
// A duplicate candidate, a retired name and an empty batch must not enqueue work.
void selective_rescan() {
    std::promise<void> entered;
    auto held = entered.get_future();
    std::promise<void> release;
    auto gate = release.get_future();
    std::promise<void> delivered;
    auto done = delivered.get_future();
    std::size_t cold = 0;
    std::size_t hot = 0;
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(1));
    take(scheduler.submit("cold", task([&]() -> Result<bool> {
        ++cold;
        return false;
    })));
    take(scheduler.submit("hot", task([&]() -> Result<bool> {
        ++hot;
        if (hot == 2) {
            delivered.set_value();
        }
        return false;
    })));
    take(scheduler.submit("barrier", task([&]() -> Result<bool> {
        entered.set_value();
        wait(gate);
        return false;
    })));
    wait(held);
    scheduler.remove("barrier");
    take(scheduler.rescan({}));
    take(scheduler.rescan(std::array{"barrier"sv, "missing"sv, "hot"sv, "hot"sv}));
    take(scheduler.rescan(std::array{"hot"sv}));
    const auto counts = scheduler.counts();
    check(counts.topics == 3 && counts.ready == 1 && counts.active == 1 && counts.followups == 0,
          "selective rescan admitted extra work");
    release.set_value();
    wait(done);
    scheduler.stop();
    check(!scheduler.failure() && cold == 1 && hot == 2, "wrong Topic selected or repeated");
    check_stopped(scheduler);
}

void capture_destruction() {
    std::atomic<bool> destroyed = false;
    detail::TopicScheduler scheduler{[] {}};
    take(scheduler.start(1));
    // Re-enter the scheduler when its last reference is released. This would
    // deadlock under mutex_ and is bounded by the scheduler CTest deadline.
    auto capture = std::shared_ptr<void>(nullptr, [&](void*) {
        destroyed = !scheduler.failure().has_value();
    });
    take(scheduler.submit("release", task([keep = std::move(capture)]() -> Result<bool> {
        return false;
    })));
    scheduler.remove("release");
    scheduler.stop();
    check(destroyed, "capture survived shutdown");
    check_stopped(scheduler);
}

void failure_stops_dispatch() {
    std::promise<void> wake;
    auto woken = wake.get_future();
    std::promise<void> entered;
    auto first = entered.get_future();
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::atomic<unsigned> signals = 0;
    std::promise<void> fault_entered;
    auto ready = fault_entered.get_future();
    std::promise<void> fault_release;
    auto fail = fault_release.get_future().share();
    bool queued_ran = false;
    detail::TopicScheduler scheduler{[&] {
        if (++signals == 1) {
            wake.set_value();
        }
    }};
    take(scheduler.start(2));
    take(scheduler.submit("late", task([&]() -> Result<bool> {
        entered.set_value();
        check(gate.wait_for(gate_timeout) == std::future_status::ready, "release later fault");
        return std::unexpected(Error{module_system::ErrorCode::HookException, module_system::ErrorOperation::Pump});
    })));
    wait(first);
    take(scheduler.submit("bad", task([&]() -> Result<bool> {
        fault_entered.set_value();
        check(fail.wait_for(gate_timeout) == std::future_status::ready, "release primary fault");
        return std::unexpected(Error{module_system::ErrorCode::BusFailed, module_system::ErrorOperation::Pump});
    })));
    wait(ready);
    take(scheduler.submit("queued", task([&]() -> Result<bool> {
        queued_ran = true;
        return false;
    })));
    fault_release.set_value();
    wait(woken);
    release.set_value();
    auto failure = scheduler.failure();
    check(failure && failure->is(module_system::ErrorCode::BusFailed), "preserve first failure");
    auto rejected = scheduler.submit("later", task([]() -> Result<bool> { return false; }));
    check(!rejected && rejected.error().is(module_system::ErrorCode::BusFailed), "stop admission after fault");
    scheduler.stop();
    check_stopped(scheduler);
    check(!queued_ran, "queued work ran after terminal failure");
    failure = scheduler.failure();
    check(signals == 1 && failure && failure->is(module_system::ErrorCode::BusFailed), "later fault replaced first");
}
}

int main() {
    try {
        parallel_and_same_topic();
        fairness();
        startup_rollback();
        rescan_during_finish();
        race_completion();
        selective_rescan();
        held_topic_turnover();
        capture_destruction();
        failure_stops_dispatch();
        std::cout << "Topic scheduler tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
