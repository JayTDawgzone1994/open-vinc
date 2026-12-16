#pragma once
#include <vinc/module/error.hpp>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vinc::detail {
// The coordinator owns membership. A task advances a finite batch by one
// turn (true) or finishes it (false) and can then start a fresh batch.
class TopicScheduler {
public:
    using Task = std::function<Result<bool>()>;
    explicit TopicScheduler(std::function<void()> wake);
    ~TopicScheduler();
    TopicScheduler(const TopicScheduler&) = delete;
    TopicScheduler& operator=(const TopicScheduler&) = delete;
    Result<void> start(std::uint32_t workers);
    Result<void> submit(const std::string& topic, std::shared_ptr<Task> task);
    void remove(const std::string& topic);
    // Borrow names only during this call. Rechecks never create or replace jobs.
    Result<void> rescan(std::span<const std::string_view> topics);
    void stop();
    std::optional<Error> failure() const;
    std::vector<std::thread::id> thread_ids() const;

#ifdef VINC_MODULE_TESTING
    struct Counts {
        std::size_t topics;
        std::size_t ready;
        std::size_t active;
        std::size_t followups;
    };
    Counts counts() const;
#endif

private:
    enum class State { Idle, Ready, Active };
    struct Job {
        std::shared_ptr<Task> current;
        std::shared_ptr<Task> next;
        State state = State::Idle;
        bool unfinished = false;
        bool removed = false;

        // Map nodes survive rehash. Link them directly so a worker can yield
        // without allocating or searching, even when removing a queued Topic.
        const std::string* topic = nullptr;
        Job* previous = nullptr;
        Job* following = nullptr;
    };
    std::function<void()> wake_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    // Keep owning keys for workers, but look up borrowed candidates without
    // allocating a string per subscription on every scan.
    struct TopicHash : std::hash<std::string_view> {
        using is_transparent = void;
    };
    std::unordered_map<std::string, Job, TopicHash, std::equal_to<>> jobs_;
    Job* head_ = nullptr;
    Job* tail_ = nullptr;
    std::vector<std::thread> workers_;
    bool committed_ = false;
    bool stopping_ = false;
    std::optional<Error> failure_;

    // The caller holds mutex_ for all queue transitions.
    Result<void> admission() const;
    void enqueue(Job& job);
    void unlink(Job& job);
    void run();
    void finish(Job& job, Result<bool> result);
};
}
