#include <vinc/bag/detail/database.hpp>
#include <vinc/time.hpp>
#include <vinc/module/base_module.hpp>
#include <vinc/osal/path.hpp>
#include <vinc_messages/message_names.hpp>
#include <vinc/module/detail/context_image_access.hpp>
#include <charconv>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#ifdef VINC_BAG_PUMP_GATE
#include "pump_gate.hpp"
#endif

namespace {
using namespace vinc;
using namespace vinc::bag;

struct Subscription {
    std::uint64_t schema = 0;
    std::optional<message_bus::detail::ImageSubscriber> subscriber;
    std::optional<Error> failure;
    std::uint64_t lost = 0;
    std::uint64_t oversized = 0;
};

class RecorderModule final : public BaseModule<RunMode::Manual> {
#ifdef VINC_BAG_TESTING
    friend struct RecorderTestAccess;
#endif
#ifdef VINC_BAG_PUMP_GATE
    bag::test::PumpGate gate_;
#endif
    std::unique_ptr<Recorder> recorder_;
    std::map<std::string, Subscription> subscriptions_;
    std::set<std::string> selected_;
    std::set<std::pair<std::string, std::uint64_t>> unknown_types_;
    std::optional<Error> callback_failure_;
    Options options_;
    bool all_ = false;
    bool failure_reported_ = false;
    std::chrono::steady_clock::time_point next_discovery_{};

    std::string cursor_;
    std::size_t uncovered_ = 0;
    std::uint64_t gap_events_ = 0;
    std::string last_gap_;
    std::optional<Error> gap_reason_;
    Deadline next_warning_{};
    Counters reported_;
    std::uint64_t reported_gaps_ = 0;

    void warn(const Counters& totals, Deadline now, bool final = false) {
        if (!final && now < next_warning_) {
            return;
        }

        const auto dropped = totals.queue_dropped - reported_.queue_dropped;
        const auto oversized = totals.oversized - reported_.oversized;
        const auto lost = totals.bus_lost - reported_.bus_lost;
        const auto gaps = gap_events_ - reported_gaps_;
        if (!dropped && !oversized && !lost && !gaps) {
            return;
        }

        std::ostringstream line;
        line << "bag: warning: queue_dropped=" << dropped << " oversized=" << oversized
             << " bus_lost=" << lost << " coverage_gaps=" << gaps << " uncovered=" << uncovered_;
        if (gaps && gap_reason_) {
            line << " last_gap=" << last_gap_ << " reason=" << error_to_string(*gap_reason_);
        }
        std::cerr << line.str() << '\n';
        next_warning_ = now + config::bag_warning_interval;
        reported_ = totals;
        reported_gaps_ = gap_events_;
    }

    void losses(Subscription& subscription) {
        if (!subscription.subscriber) {
            return;
        }

        const auto stats = subscription.subscriber->stats();
        if (stats.lost_messages == subscription.lost && stats.oversized_messages == subscription.oversized) {
            return;
        }

        recorder_->observe_losses(stats.lost_messages - subscription.lost,
                                  stats.oversized_messages - subscription.oversized);
        subscription.lost = stats.lost_messages;
        subscription.oversized = stats.oversized_messages;
    }

    void finish() {
        // Retain only unresolved diagnostics for status after finish.
        for (auto item = subscriptions_.begin(); item != subscriptions_.end();) {
            if (item->second.failure) {
                ++item;
            } else {
                losses(item->second);
                item = subscriptions_.erase(item);
            }
        }

        if (recorder_) {
            warn(recorder_->status().counters, std::chrono::steady_clock::now(), true);
            recorder_->finish(callback_failure_);
        }
    }

    Result<Subscription> subscribe(const std::string& topic, std::uint64_t schema) {
        auto subscribed = vinc::detail::ContextImageAccess::subscribe(
            context, topic, schema,
            [this](message_bus::detail::ImageDelivery image) {
#ifdef VINC_BAG_PUMP_GATE
                gate_.before_enqueue();
#endif
                auto result = recorder_->enqueue(std::move(image));
                if (!result && !result.error().is(ErrorCode::CapacityExceeded) &&
                    !result.error().is(ErrorCode::Closed)) {
                    callback_failure_ = result.error();
                }
            },
            {.start = message_bus::StartPosition::NewOnly, .max_message_bytes = options_.message_bytes});
        if (!subscribed) {
            return std::unexpected(subscribed.error());
        }

        return Subscription{schema, std::move(*subscribed), {}};
    }

    // Inspect the direct Bus cause before another wrapper can truncate it.
    // Session, protocol and unrelated I/O failures must stop this recording.
    static bool retryable_subscription(const Error& failure) {
        const auto causes = failure.causes();
        if (!failure.is(module_system::ErrorCode::BusFailed) || causes.empty()) {
            return false;
        }

        const auto& cause = causes.front();
        const auto error = Error::from_raw(cause.domain, cause.code, cause.operation);
        return error.is(message_bus::ErrorCode::ResourceExhausted) ||
               error.is(message_bus::ErrorCode::CapacityExceeded) ||
               error.is(message_bus::ErrorCode::TypeMismatch) ||
               (error.is(message_bus::ErrorCode::Io) &&
                error.is_operation(message_bus::ErrorOperation::Subscribe));
    }

    void mark_gap(const std::string& name, Subscription& entry, Error reason) {
        // Count one gap per interruption, not one for each repeated scan.
        if (!entry.failure) {
            ++uncovered_;
            ++gap_events_;
            last_gap_ = name;
            gap_reason_ = reason;
        }
        entry.failure = reason;
    }

    Result<void> reconcile(const message_bus::TopicInfo& topic) {
        auto& entry = subscriptions_[topic.name];
        if (entry.schema != topic.schema) {
            losses(entry);
            if (entry.failure) {
                --uncovered_;
            }
            entry = {};
            entry.schema = topic.schema;
        }
        if (entry.subscriber) {
            return {};
        }

        const auto type = message::name_for_hash(topic.schema);
        auto saved = recorder_->discover({topic.name, std::string(type), topic.schema, !type.empty()});
        if (!saved) {
            if (!saved.error().is(ErrorCode::CapacityExceeded)) {
                return saved;
            }

            mark_gap(topic.name, entry, saved.error());
            return {};
        }

        auto subscribed = subscribe(topic.name, topic.schema);
        if (!subscribed) {
            const auto failure = wrap_error(ErrorCode::BusFailed, ErrorOperation::Discover, subscribed.error());
            if (!retryable_subscription(subscribed.error())) {
                return std::unexpected(failure);
            }

            mark_gap(topic.name, entry, failure);
            return {};
        }

        if (entry.failure) {
            --uncovered_;
        }
        entry = std::move(*subscribed);
        if (type.empty() && unknown_types_.emplace(topic.name, topic.schema).second) {
            std::cout << "bag: " << topic.name << " hash=" << topic.schema
                      << " unknown type (recording image)\n" << std::flush;
        }
        return {};
    }

    Result<void> discover() {
        auto page = context.list_topics(cursor_);
        if (!page) {
            return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Discover, page.error()));
        }

        // Merge only the sorted range proven by this page. Unknown suffixes
        // stay subscribed. Resume after the last examined key, even on removal.
        auto known = subscriptions_.upper_bound(cursor_);
        auto current = page->topics.begin();
        std::size_t changes = 0;
        while (changes < config::bag_discovery_attempts) {
            const bool end = current == page->topics.end();
            if (end && (!page->next.empty() || known == subscriptions_.end())) {
                break;
            }

            if (known != subscriptions_.end() && (end || known->first < current->name)) {
                cursor_ = known->first;
                losses(known->second);
                if (known->second.failure) {
                    --uncovered_;
                }
                known = subscriptions_.erase(known);
                ++changes;
                continue;
            }

            const bool present = known != subscriptions_.end() && known->first == current->name;
            // Dedicated rows remain visible in the directory. Advance the cursor
            // without treating them as a failed subscription or a coverage gap.
            const bool selected = !current->name.starts_with('!') && (all_ || selected_.contains(current->name));
            if (selected && (!present || !known->second.subscriber || known->second.schema != current->schema)) {
                auto updated = reconcile(*current);
                if (!updated) {
                    return updated;
                }

                ++changes;
            }
            if (present) {
                ++known;
            }
            cursor_ = current->name;
            ++current;
        }

        if (current == page->topics.end() && page->next.empty() && known == subscriptions_.end()) {
            cursor_.clear();
            next_discovery_ = std::chrono::steady_clock::now() + config::bag_discovery_interval;
        } else {
            // A pump turn separates pages and batches of subscription requests.
            next_discovery_ = {};
        }
        return {};
    }

    Result<void> record(const std::vector<std::string>& args) {
        if (args.size() < 3 || (recorder_ && !recorder_->status().finished)) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
        }

        Options options;
        std::set<std::string> selected;
        bool all = false;
        for (std::size_t index = 2; index < args.size(); ++index) {
            if (args[index] == "--all") {
                all = true;
            } else if (args[index] == "--topic" && index + 1 < args.size()) {
                const auto& name = args[++index];
                if (name.starts_with('!')) {
                    return std::unexpected(Error{ErrorCode::DedicatedTopicUnsupported, ErrorOperation::Command});
                }
                if (!message_bus::detail::valid_address(name)) {
                    return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
                }

                selected.insert(name);
            } else if ((args[index] == "--database-bytes" || args[index] == "--queue-bytes" ||
                        args[index] == "--message-bytes") &&
                       index + 1 < args.size()) {
                const auto option = args[index++];
                std::uint64_t value = 0;
                const auto& text = args[index];
                auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !value) {
                    return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
                }

                if (option == "--database-bytes") {
                    options.database_bytes = value;
                } else if (option == "--queue-bytes") {
                    options.queue_bytes = value;
                } else {
                    options.message_bytes = value;
                }
            } else {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
            }
        }

        const bool missing_selection = !all && selected.empty();
        const bool conflicting_selection = all && !selected.empty();
        if (missing_selection || conflicting_selection) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
        }

        auto path = osal::path_from_utf8(args[1]);
        if (!path) {
            return std::unexpected(wrap_error(ErrorCode::FileFailed, ErrorOperation::Command, path.error()));
        }

        // A failed worker can finish between the main-loop check and this command.
        // Retire its subscriptions before replacing the callback's Recorder owner.
        if (recorder_) {
            const auto previous = recorder_->status();
            if (previous.failure && !failure_reported_) {
                std::cerr << "bag: previous recording failed: " << error_to_string(*previous.failure) << '\n';
            }

            finish();
        }

        auto created = Recorder::create(*path, options);
        if (!created) {
            return std::unexpected(created.error());
        }

        recorder_ = std::move(*created);
        options_ = options;
        selected_ = std::move(selected);
        all_ = all;
        subscriptions_.clear();
        cursor_.clear();
        uncovered_ = 0;
        gap_events_ = 0;
        last_gap_.clear();
        gap_reason_.reset();
        next_warning_ = {};
        reported_ = {};
        reported_gaps_ = 0;
        unknown_types_.clear();
        callback_failure_.reset();
        failure_reported_ = false;
        next_discovery_ = {};
        std::cout << "bag: recording " << args[1] << '\n' << std::flush;
        return {};
    }

    Result<void> info(const std::string& directory) {
        auto path = osal::path_from_utf8(directory);
        if (!path) {
            return std::unexpected(wrap_error(ErrorCode::FileFailed, ErrorOperation::Inspect, path.error()));
        }

        bool printed = false;
        auto result = bag::detail::inspect_batches(*path, [&](const Info& batch) -> Result<void> {
            if (!printed) {
                std::cout << "bag: completed=" << batch.completed << " written=" << batch.counters.written
                          << " queue_dropped=" << batch.counters.queue_dropped
                          << " bus_lost=" << batch.counters.bus_lost << " oversized=" << batch.counters.oversized
                          << " start_utc_ns=" << batch.start_utc_ns << '\n';
                printed = true;
            }
            print_rows(batch);
            return {};
        });
        if (!result && printed) {
            std::cerr << "bag: incomplete metadata listing\n";
        }
        std::cout.flush();
        return result;
    }

    static void print_rows(const Info& batch) {
        for (const auto& entry : batch.topics) {
            const bool known = !message::name_for_hash(entry.topic.schema).empty();
            const bool same_name = message::hash_for_name(entry.topic.type) != 0;
            const char* state = "unknown type";
            if (known) {
                state = "known type";
            } else if (same_name) {
                state = "schema mismatch";
            }

            std::cout << entry.topic.name << " type=" << entry.topic.type << " hash=" << entry.topic.schema
                      << " type_known_at_recording=" << entry.topic.type_known << " records=" << entry.records
                      << " first_utc=" << vinc::format_utc(entry.first_timestamp)
                      << " last_utc=" << vinc::format_utc(entry.last_timestamp) << " "
                      << state << '\n';
        }

        for (const auto& source : batch.sources) {
            std::cout << "publisher=" << source.publisher << " publisher_id=" << source.publisher_id
                      << " records=" << source.records << '\n';
        }
    }

public:
    RecorderModule() : BaseModule("recorder") {
    }

    Result<std::string> on_name(std::vector<std::string>& args) override {
        // Shell includes the ModuleType target; direct Manager callers may omit it.
        if (!args.empty() && args.front() == "bagRecorder") {
            args.erase(args.begin());
        }

        auto name = get_module_name();
        if (args.size() >= 2 && args.front() == "--name") {
            name = args[1];
            args.erase(args.begin(), args.begin() + 2);
        }

        return name;
    }

    Result<void> on_start(const std::vector<std::string>& args) override {
        if (args.empty()) {
            return {};
        }

        if (args.front() == "record") {
            return record(args);
        }

        if (args.size() == 2 && args.front() == "info") {
            return info(args[1]);
        }

        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
    }

    Result<void> main() override {
        while (context.living()) {
            if (recorder_ && recorder_->status().accepting) {
                if (std::chrono::steady_clock::now() >= next_discovery_) {
                    auto discovered = discover();
                    if (!discovered) {
                        callback_failure_ = discovered.error();
                    }
                }

                for (auto& [name, subscription] : subscriptions_) {
                    losses(subscription);
                }
            }

            if (recorder_) {
                auto state = recorder_->status();
                warn(state.counters, std::chrono::steady_clock::now());
                if (!failure_reported_ && (callback_failure_ || state.failure)) {
                    finish();
                    std::cerr << "bag: recording stopped: "
                              << error_to_string(callback_failure_ ? *callback_failure_ : *state.failure)
                              << '\n';
                    failure_reported_ = true;
                }
            }

            auto pumped = context.pumpOnce();
            if (!pumped) {
                callback_failure_ = wrap_error(ErrorCode::BusFailed, ErrorOperation::Enqueue, pumped.error());
                return std::unexpected(*callback_failure_);
            }

            if (pumped->stopped || !context.living()) {
                break;
            }

            // Busy batches return through maintenance before pumping again. Never
            // sleep with a known batch of work, or starve discovery/fault checks.
            const bool more_pages = recorder_ && recorder_->status().accepting && !cursor_.empty();
            if (pumped->callbacks != 0 || pumped->commands != 0 || more_pages) {
                continue;
            }

            auto deadline = Deadline::max();
            if (recorder_ && recorder_->status().accepting) {
                deadline = next_discovery_;
            }
            // Inactive recordings may retain an expired discovery timestamp.
            // Use the Host fallback then, rather than spinning on that old time.
            auto waited = context.waitForWork(deadline);
            if (!waited) {
                callback_failure_ = wrap_error(ErrorCode::WaitFailed, ErrorOperation::Wait, waited.error());
                return std::unexpected(*callback_failure_);
            }
        }

        return {};
    }

    Result<void> on_stop() override {
        finish();
        if (recorder_) {
            return recorder_->wait();
        }

        return {};
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        if (!args.empty() && args.front() == get_module_name()) {
            args.erase(args.begin());
        }

        if (args.empty()) {
            std::cout << "bagRecorder: record DIR (--all | --topic NAME...) [--database-bytes N] "
                         "[--queue-bytes N] [--message-bytes N]; status; finish; info DIR\n";
            std::cout.flush();
            return 0;
        }

#ifdef VINC_BAG_PUMP_GATE
        if (args[0] == "test-gate" && args.size() == 2) {
            return gate_.arm(args[1]);
        }
#endif
        if (args[0] == "record") {
            auto result = record(args);
            if (!result) {
                return std::unexpected(result.error());
            }
        } else if (args[0] == "finish" && args.size() == 1) {
            finish();
        } else if (args[0] == "status" && args.size() == 1) {
            if (!recorder_) {
                std::cout << "bag: idle\n";
            } else {
                const auto state = recorder_->status();
                std::cout << "bag: accepting=" << state.accepting << " finished=" << state.finished
                          << " written=" << state.counters.written
                          << " queue_dropped=" << state.counters.queue_dropped
                          << " bus_lost=" << state.counters.bus_lost
                          << " oversized=" << state.counters.oversized
                          << " pending_bytes=" << state.pending_bytes
                          << " unknown_types_topics=" << unknown_types_.size()
                          << " coverage_gaps=" << gap_events_ << " uncovered=" << uncovered_
                          << " failed=" << (state.failure.has_value() || callback_failure_.has_value())
                          << '\n';
                for (const auto& [name, subscription] : subscriptions_) {
                    if (subscription.failure) {
                        std::cout << "bag: uncovered=" << name
                                  << " reason=" << error_to_string(*subscription.failure) << '\n';
                    }
                }
            }
        } else if (args[0] == "info" && args.size() == 2) {
            auto result = info(args[1]);
            if (!result) {
                return std::unexpected(result.error());
            }
        } else {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Command});
        }

        // A successful command reply must not leave its text in the child CRT buffer.
        std::cout.flush();
        return 0;
    }
};
}
REGISTER_MODULE(RecorderModule, "bagRecorder")
