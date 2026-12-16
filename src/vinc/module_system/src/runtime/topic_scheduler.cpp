#include <vinc/module/detail/topic_scheduler.hpp>
#include <vinc/config.hpp>
#include <vinc/osal/error.hpp>
#include <algorithm>
#include <system_error>

namespace vinc::detail {
namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;
}

TopicScheduler::TopicScheduler(std::function<void()> wake) : wake_(std::move(wake)) {
}

TopicScheduler::~TopicScheduler() {
    stop();
}

Result<void> TopicScheduler::start(std::uint32_t workers) {
    if (workers == 0 || workers > config::module_topic_worker_limit) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::StartWorker});
    }
    if (committed_ || stopping_ || !workers_.empty()) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::StartWorker});
    }

    try {
        workers_.reserve(workers);
        for (std::uint32_t index = 0; index < workers; ++index) {
#ifdef VINC_MODULE_TESTING
            topic_scheduler_test_before_start(index);
#endif
            workers_.emplace_back([this] { run(); });
        }
    } catch (const std::bad_alloc&) {
        stop();
        return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::StartWorker});
    } catch (const std::system_error& error) {
        stop();
        return std::unexpected(Error{ErrorCode::ThreadFailed, ErrorOperation::StartWorker,
                                     osal::native_error(error.code())});
    }

    // No worker may dispatch before every thread was successfully created.
    {
        std::lock_guard lock(mutex_);
        committed_ = true;
    }
    changed_.notify_all();
    return {};
}

Result<void> TopicScheduler::admission() const {
    if (failure_) {
        return std::unexpected(*failure_);
    }
    if (stopping_ || !committed_) {
        return std::unexpected(Error{ErrorCode::Closing, ErrorOperation::Pump});
    }

    return {};
}

void TopicScheduler::enqueue(Job& job) {
    job.state = State::Ready;
    job.previous = tail_;
    if (tail_) {
        tail_->following = &job;
    } else {
        head_ = &job;
    }
    tail_ = &job;
}

void TopicScheduler::unlink(Job& job) {
    if (job.previous) {
        job.previous->following = job.following;
    } else {
        head_ = job.following;
    }
    if (job.following) {
        job.following->previous = job.previous;
    } else {
        tail_ = job.previous;
    }
    job.previous = nullptr;
    job.following = nullptr;
}

Result<void> TopicScheduler::submit(const std::string& topic, std::shared_ptr<Task> task) {
    {
        std::lock_guard lock(mutex_);
        auto allowed = admission();
        if (!allowed) {
            return allowed;
        }

        auto [entry, inserted] = jobs_.try_emplace(topic);
        auto& job = entry->second;
        if (inserted) {
            job.topic = &entry->first;
        }
        // Never replace the batch a worker owns or has yielded mid-read.
        // Swapping moves the superseded capture outside the critical section.
        if (job.state == State::Active || job.unfinished) {
            job.next.swap(task);
            return {};
        }

        job.current.swap(task);
        if (job.state == State::Ready) {
            return {};
        }
        enqueue(job);
    }
    changed_.notify_one();
    return {};
}

void TopicScheduler::remove(const std::string& topic) {
    std::shared_ptr<Task> current;
    std::shared_ptr<Task> next;
    std::lock_guard lock(mutex_);
    const auto entry = jobs_.find(topic);
    if (entry == jobs_.end()) {
        return;
    }

    auto& job = entry->second;
    next = std::move(job.next);
    if (job.state == State::Active) {
        // Pin the name until finish(). A re-registration can only fill next.
        job.removed = true;
        return;
    }
    if (job.state == State::Ready) {
        unlink(job);
    }
    current = std::move(job.current);
    jobs_.erase(entry);
}

Result<void> TopicScheduler::rescan(std::span<const std::string_view> topics) {
    std::size_t added = 0;
    {
        std::lock_guard lock(mutex_);
        auto allowed = admission();
        if (!allowed) {
            return allowed;
        }

        for (const auto topic : topics) {
            auto entry = jobs_.find(topic);
            if (entry == jobs_.end() || entry->second.removed) {
                continue;
            }

            auto& job = entry->second;
            if (job.state == State::Idle) {
                enqueue(job);
                ++added;
            } else if (!job.next && (job.state == State::Active || job.unfinished)) {
                // A fresh queued turn has not captured a boundary yet. Only an
                // active or yielded batch needs a check beyond its boundary.
                job.next = job.current;
            }
        }
    }
    for (std::size_t index = 0; index < (std::min)(added, workers_.size()); ++index) {
        changed_.notify_one();
    }
    return {};
}

void TopicScheduler::run() {
    for (;;) {
        Job* job;
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [&] { return stopping_ || (committed_ && head_); });
            if (stopping_) {
                return;
            }
            job = head_;
            unlink(*job);
            job->state = State::Active;
        }

        Result<bool> result;
        try {
            result = (*job->current)();
        } catch (const std::bad_alloc&) {
            result = std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::Pump});
        } catch (...) {
            result = std::unexpected(Error{ErrorCode::HookException, ErrorOperation::SubscriptionCallback});
        }
        finish(*job, std::move(result));
    }
}

void TopicScheduler::finish(Job& job, Result<bool> result) {
    std::shared_ptr<Task> retired;
    {
        std::lock_guard lock(mutex_);
        if (!result && !failure_) {
            failure_ = result.error();
            stopping_ = true;
        } else if (stopping_) {
            return;
        } else {
            job.unfinished = *result && !job.removed;
            if (!job.unfinished && job.next) {
                retired = std::move(job.current);
                job.current = std::move(job.next);
                job.removed = false;
            } else if (job.removed) {
                retired = std::move(job.current);
                jobs_.erase(jobs_.find(*job.topic));
                return;
            } else if (!job.unfinished) {
                job.state = State::Idle;
                return;
            }

            // This worker loops back to claim the FIFO head. Yielding creates
            // no extra runnable work and needs no broadcast to idle workers.
            enqueue(job);
            return;
        }
    }
    changed_.notify_all();
    // Only the first failure wakes the coordinator. Fallback also observes it.
    try {
        wake_();
    } catch (...) {
    }
}

void TopicScheduler::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();
    // All callbacks have returned. Destroy their captures after unlocking.
    decltype(jobs_) retired;
    {
        std::lock_guard lock(mutex_);
        head_ = nullptr;
        tail_ = nullptr;
        retired.swap(jobs_);
    }
}

#ifdef VINC_MODULE_TESTING
TopicScheduler::Counts TopicScheduler::counts() const {
    std::lock_guard lock(mutex_);
    Counts result{jobs_.size(), 0, 0, 0};
    for (auto* item = head_; item && result.ready <= result.topics; item = item->following) {
        ++result.ready;
    }
    for (const auto& [_, job] : jobs_) {
        result.active += job.state == State::Active;
        result.followups += job.next != nullptr;
    }
    return result;
}
#endif

std::optional<Error> TopicScheduler::failure() const {
    std::lock_guard lock(mutex_);
    return failure_;
}

std::vector<std::thread::id> TopicScheduler::thread_ids() const {
    std::vector<std::thread::id> result;
    result.reserve(workers_.size());
    for (const auto& worker : workers_) {
        result.push_back(worker.get_id());
    }
    return result;
}
}
