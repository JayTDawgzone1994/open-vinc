#include <vinc/ui/detail/topic_monitor.hpp>
#include <vinc/ui/detail/bus_visibility.hpp>
#include <vinc/ui/detail/topic_history.hpp>
#include <vinc/ui/detail/graph.hpp>
#include <vinc/ui/error.hpp>
#include <vinc/time.hpp>
#include <vinc/message/detail/preview.hpp>
#include <vinc/message_bus/detail/query_protocol.hpp>
#include <vinc_messages/message_types.hpp>
#include <nlohmann/json.hpp>
#include <type_traits>

namespace vinc::ui::detail {
static_assert(dedicated_key_bytes == message_bus::detail::maximum_dedicated_key_bytes);
static_assert(query_cursor_bytes >= message_bus::detail::query_cursor_bytes);

namespace {
using Json = nlohmann::json;
using Clock = MonitorClock;

Json number(std::uint64_t value) {
    // IDs, timestamps and counters remain lossless in browser JavaScript.
    return std::to_string(value);
}

Json publisher_json(const message_bus::PublisherDiagnostics& publisher, std::optional<double> hz) {
    const auto& stats = publisher.stats;
    return Json{{"id", number(publisher.id)}, {"mid", number(publisher.owner)}, {"name", publisher.name},
        {"active", publisher.ring_epoch != 0}, {"hz", hz ? Json(*hz) : Json(nullptr)}, {"slots", stats.effective_slots},
        {"requested_slots", stats.requested_slots}, {"message_bytes", number(stats.max_message_bytes)},
        {"shared_bytes", number(stats.shared_bytes)}, {"published", number(stats.published)},
        {"collisions", number(stats.collisions)}, {"wait_ns", number(stats.total_wait_ns)},
        {"reader_timeouts", number(stats.reader_timeouts)},
        {"longest_wait_ns", number(stats.longest_wait_ns)}, {"current_wait_ns", number(stats.current_wait_ns)}};
}

std::string type_name(std::uint64_t schema) {
    std::string name;
    message::visit_types([&]<class T> {
        if (T::schema().hash == schema) {
            name = T::message_name;
        }
    });
    return name;
}
}

struct TopicMonitor::Impl {
    Context& context;
    struct History {
        std::uint64_t schema = 0;
        Clock::time_point touched{};
        TopicHistory samples;
    };
    std::map<std::string, History> history;
    struct Preview {
        std::uint64_t schema;
        std::function<Json()> read;
        Clock::time_point touched = Clock::now();
    };
    std::map<std::string, Preview> previews;
    QueryRequests requests;

    explicit Impl(Context& owner) : context(owner), requests([this](const Query& query, Deadline deadline) {
        return execute(query, deadline);
    }) {
    }

    void expire() {
        const auto now = Clock::now();
        std::erase_if(history, [&](const auto& item) {
            return now - item.second.touched >= config::ui_preview_idle_timeout;
        });
        std::erase_if(previews, [&](const auto& item) {
            return now - item.second.touched >= config::ui_preview_idle_timeout;
        });
    }

    template<class Topic>
    Json diagnostics(const Topic& topic, Clock::time_point now) {
        constexpr bool detailed = std::is_same_v<Topic, message_bus::TopicDiagnostics>;
        // Eviction bounds monitoring memory, never registration or browsing.
        // An evicted history starts again as unmeasured on its next demand.
        auto found = history.find(topic.name);
        if (found == history.end() && history.size() >= config::ui_history_entries) {
            auto oldest = std::min_element(history.begin(), history.end(), [](const auto& left, const auto& right) {
                return left.second.touched < right.second.touched;
            });
            history.erase(oldest);
        }
        auto& entry = history[topic.name];
        if (entry.schema != topic.schema) {
            entry = History{};
            entry.schema = topic.schema;
        }
        entry.touched = now;
        std::map<std::uint64_t, std::optional<double>> rates;
        const auto status = entry.samples.observe(topic, now, rates);
        Json publishers = Json::array();
        double hz = 0;
        bool measured = true;
        std::size_t active = 0;
        bool waiting = false;
        for (const auto& publisher : topic.publishers) {
            const auto rate = rates.at(publisher.id);
            if (publisher.ring_epoch) {
                ++active;
                if (rate) {
                    hz += *rate;
                } else {
                    measured = false;
                }
            }
            waiting = waiting || counters(publisher).current_wait_ns != 0;
            if constexpr (detailed) {
                publishers.push_back(publisher_json(publisher, rate));
            } else {
                // Browser BigInt can sum several 64-bit counters without overflow.
                publishers.push_back({{"id", number(publisher.id)}, {"active", publisher.ring_epoch != 0},
                    {"collisions", number(publisher.collisions)}});
            }
        }
        const auto type = type_name(topic.schema);
        std::string reason = "No recent issue observed";
        if (entry.samples.read_failed) {
            reason = "Message read failed";
        } else if (status == "idle") {
            reason = topic.name.starts_with('!') ? "Waiting for the designated subscriber" :
                "Registered without a RingBuffer. Previewing requests a subscription.";
        } else if (waiting) {
            reason = "Writer waiting for a reader to release a slot";
        } else if (status == "yellow") {
            reason = "Recent contention or subscriber loss; recovering";
        }
        Json result{{"name", topic.name}, {"schema", number(topic.schema)},
            {"type", type.empty() ? "Unknown type" : type}, {"known_type", !type.empty()},
            {"active_publishers", active},
            {"hz", active && measured ? Json(hz) : Json(nullptr)}, {"status", status}, {"reason", reason},
            {"subscribers", topic.subscribers}, {"lost", number(topic.lost_messages)},
            {"oversized", number(topic.oversized_messages)}, {"publishers", std::move(publishers)}};
        if constexpr (detailed) {
            result["overwrites"] = number(topic.overwrite_events);
        } else {
            result["publisher_count"] = topic.publishers.size();
        }

        return result;
    }

    Result<std::string> execute(const Query& query, Deadline deadline) {
        expire();
        Json data{{"apiVersion", topic_api_version}};
        if (query.kind == QueryKind::Topics) {
            message_bus::TopicQuery selection{query.search, query.schema, query.cursor,
                bus_visibility(query.visibility)};
            // Reject malformed or mismatched browser cursors as HTTP 400 before
            // dispatch. The Bus still validates its own generation and filters.
            if (!selection.cursor.empty() && !message_bus::detail::query_position(selection)) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
            }

            auto page = context.query_topic_diagnostics(std::move(selection), deadline);
            if (!page) {
                return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::InspectTopics, page.error()));
            }
            data["policy"] = {
                {"sample_ms", std::chrono::duration_cast<std::chrono::milliseconds>(config::ui_topic_sample_interval).count()},
                {"preview_ms", config::ui_preview_interval.count()},
                {"red_wait_ms", std::chrono::duration_cast<std::chrono::milliseconds>(config::ui_topic_red_wait).count()},
                {"rate_window_ms", std::chrono::duration_cast<std::chrono::milliseconds>(config::ui_topic_rate_window).count()}
            };
            data["topics"] = Json::array();
            const auto sampled_at = Clock::now();
            for (const auto& topic : page->topics) {
                data["topics"].push_back(diagnostics(topic, sampled_at));
            }
            data["next"] = page->next;
            data["complete"] = page->next.empty();
        } else if (query.kind == QueryKind::Diagnostics || query.kind == QueryKind::Preview) {
            if (query.kind == QueryKind::Preview && query.topic.starts_with('!')) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
            }
            auto topic = context.inspect_topic(query.topic, deadline);
            if (!topic) {
                return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::InspectTopics, topic.error()));
            }
            if (!*topic) {
                previews.erase(query.topic);
                history.erase(query.topic);
                data["state"] = "missing";
            } else if (query.kind == QueryKind::Diagnostics) {
                data["state"] = "ready";
                data["topic"] = diagnostics(**topic, Clock::now());
            } else {
                data = preview(**topic);
                data["apiVersion"] = topic_api_version;
                if (auto entry = history.find(query.topic); entry != history.end()) {
                    entry->second.samples.read_result(data["state"] == "error", Clock::now());
                }
            }
        } else {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::InspectTopics});
        }
        auto text = data.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (text.size() > query_response_bytes) {
            return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::InspectTopics});
        }
        return text;
    }

    template<class T> Result<Preview> subscribe(const std::string& topic) {
        auto subscribed = context.subscribe<T>(topic,
            {.start = message_bus::StartPosition::NewOnly, .max_message_bytes = config::ui_preview_message_bytes});
        if (!subscribed) {
            return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Preview, subscribed.error()));
        }

        auto subscriber = std::make_shared<message_bus::Subscriber<T>>(std::move(*subscribed));
        return Preview{T::schema().hash, [subscriber]() -> Json {
            auto message = subscriber->get_last();
            if (!message) {
                const auto& error = message.error();
                if (error.is(message_bus::ErrorCode::NoPublishedData)) {
                    return Json{{"state", "empty"}};
                }
                if (error.is(message_bus::ErrorCode::CapacityExceeded)) {
                    return Json{{"state", "too_large"}, {"limit_bytes", number(config::ui_preview_message_bytes)}};
                }

                return Json{{"state", "error"}, {"error", error_to_string(
                    wrap_error(ErrorCode::BusFailed, ErrorOperation::Preview, error))}};
            }

            const auto& value = **message;
            auto text = message::detail::preview(value, {config::ui_preview_text_bytes,
                config::ui_preview_elements, config::ui_preview_nodes, config::ui_preview_depth,
                config::ui_preview_string_bytes});
            auto utc = format_utc(value.get_message_timestamp());
            return Json{{"state", "ready"}, {"publisher", value.publisher_name()},
                {"publisher_id", number(value.publisher_instance())},
                {"timestamp", number(value.get_message_timestamp())}, {"utc", utc},
                {"count", number(value.get_topic_count())}, {"text", std::move(text)},
                {"limits", "Bounded preview; arrays and strings may be truncated"}};
        }};
    }

    Json preview(const message_bus::TopicDiagnostics& topic) {
        const auto& name = topic.name;
        if (topic.publishers.empty()) {
            previews.erase(name);
            return Json{{"state", "empty"}};
        }

        auto current = previews.find(name);
        if (current != previews.end() && current->second.schema != topic.schema) {
            previews.erase(current);
        }

        if (!previews.contains(name)) {
            if (previews.size() >= config::ui_preview_topics) {
                return Json{{"state", "error"}, {"error", "Concurrent preview capacity reached"}};
            }
            bool known = false;
            Result<void> attached;
            message::visit_types([&]<class T> {
                if (!known && T::schema().hash == topic.schema) {
                    known = true;
                    auto result = subscribe<T>(name);
                    if (result) {
                        previews.emplace(name, std::move(*result));
                    } else {
                        attached = std::unexpected(result.error());
                    }
                }
            });
            if (!known) {
                return Json{{"state", "unknown"}};
            }
            if (!attached) {
                return Json{{"state", "error"}, {"error", error_to_string(attached.error())}};
            }
        }

        auto& current_preview = previews.at(name);
        current_preview.touched = Clock::now();
        return current_preview.read();
    }


};

TopicMonitor::TopicMonitor(Context& context) : impl_(std::make_unique<Impl>(context)) {
}
TopicMonitor::~TopicMonitor() = default;

void TopicMonitor::poll() {
    impl_->expire();
    impl_->requests.process();
}

Result<std::string> TopicMonitor::read(const Query& query) {
    return impl_->requests.request(query);
}

void TopicMonitor::stop() {
    impl_->requests.stop();
}
}
