#include <vinc/ui/detail/graph.hpp>
#include <vinc/ui/detail/bus_visibility.hpp>
#include <vinc/message_bus/detail/connections_protocol.hpp>
#include <vinc/module/context.hpp>
#include <vinc/module/mid.hpp>
#include <nlohmann/json.hpp>

namespace vinc::ui::detail {
namespace {
using nlohmann::json;
constexpr unsigned graph_cursor_version = 3;

json notification_json(const NotificationHealth& health) {
    return json{{"degraded", health.degraded}, {"targetMid", std::to_string(health.target_mid)},
        {"failures", std::to_string(health.failures)}, {"reopenAttempts", std::to_string(health.reopen_attempts)},
        {"recoveries", std::to_string(health.recoveries)}, {"firstFailure", std::to_string(health.first_failure)},
        {"lastError", health.last_error ? error_to_string(*health.last_error) : std::string{}}};
}

json module_json(const ModuleInfo& module) {
    // Identity and elapsed milliseconds must survive JavaScript's integer precision limit.
    const bool ready = module.state == ModuleState::Running;
    const auto& report = module.health;
    json row{{"mid", std::to_string(module.mid)}, {"name", module.name},
        {"type", module.module_type}, {"state", static_cast<std::uint32_t>(module.state)},
        {"ready", ready}, {"health", health_name(report.level)}, {"reason", nullptr},
        {"changedAgoMs", nullptr}, {"current", ready && report.revision != 0},
        {"notifications", {{"observed", module.notifications.observed},
            {"receiver", notification_json(module.notifications.receiver)},
            {"localSender", notification_json(module.notifications.local_sender)},
            {"publisherRoutes", notification_json(module.notifications.publisher_routes)}}}};
    if (!report.reason().empty()) {
        row["reason"] = report.reason();
    }
    if (const auto age = report.changed_ago_ms()) {
        row["changedAgoMs"] = std::to_string(*age);
    }

    return row;
}

Result<void> available(Context& context, Deadline deadline) {
    if (!context.living()) {
        return std::unexpected(Error{ErrorCode::Closing, ErrorOperation::Graph});
    }

    if (std::chrono::steady_clock::now() >= deadline) {
        return std::unexpected(Error{ErrorCode::Timeout, ErrorOperation::Graph});
    }

    return {};
}
}

Result<std::string> collect_graph(Context& context, const Query& query,
    const std::string& generation, Deadline deadline) {
    const bool modules_query = query.kind == QueryKind::Modules;
    if (!modules_query && query.kind != QueryKind::Connections) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
    }
    auto ready = available(context, deadline);
    if (!ready) {
        return std::unexpected(ready.error());
    }
    const std::string kind = modules_query ? "modules" : "connections";
    const auto visibility = static_cast<unsigned>(query.visibility);
    MID after = 0;
    message_bus::ConnectionCursor cursor;
    cursor.visibility = bus_visibility(query.visibility);
    if (!query.cursor.empty()) {
        if (query.cursor.size() > query_cursor_bytes) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
        }
        const auto value = json::parse(query.cursor, nullptr, false);
        const bool same_view = value.contains("version") && value["version"].is_number_unsigned() &&
            value["version"] == graph_cursor_version && value.contains("visibility") &&
            value["visibility"].is_number_unsigned() && value["visibility"] == visibility;
        const bool same_traversal = value.contains("generation") && value["generation"] == generation &&
            value.contains("kind") && value["kind"] == kind;
        if (!same_view || !same_traversal || !value.contains("id") || !value["id"].is_number_unsigned()) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
        }

        after = value["id"].get<std::uint64_t>();
        if (!after || (modules_query && !valid_mid(after))) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
        }

        if (!modules_query) {
            if (!value.contains("topic") || !value["topic"].is_string() ||
                !value.contains("role") || !value["role"].is_number_unsigned() ||
                (value["role"] != static_cast<std::uint32_t>(message_bus::ConnectionRole::Publisher) &&
                 value["role"] != static_cast<std::uint32_t>(message_bus::ConnectionRole::Subscriber))) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
            }
            cursor.topic = value["topic"].get<std::string>();
            cursor.role = static_cast<message_bus::ConnectionRole>(value["role"].get<std::uint32_t>());
            cursor.id = after;
            if (!message_bus::detail::valid_cursor(cursor)) {
                return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::Graph});
            }
        }
    }
    json modules = json::array();
    json connections = json::array();
    // Both traversals belong to the same view even though isolated Modules
    // stay visible in every mode. Never resume a page from another view.
    json continued{{"version", graph_cursor_version}, {"generation", generation},
        {"kind", kind}, {"visibility", visibility}};
    bool more = false;
    if (modules_query) {
        auto page = context.list_modules(after, deadline);
        if (!page) {
            return std::unexpected(wrap_error(ErrorCode::ModuleFailed, ErrorOperation::Graph, page.error()));
        }
        for (const auto& module : page->modules) {
            modules.push_back(module_json(module));
        }
        more = page->next != 0;
        continued["id"] = page->next;
    } else {
        auto page = context.list_topic_connections(std::move(cursor), deadline);
        if (!page) {
            return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Graph, page.error()));
        }
        for (const auto& connection : page->connections) {
            const bool publisher = connection.key.role == message_bus::ConnectionRole::Publisher;
            json row{{"mid", std::to_string(connection.mid)}, {"topic", connection.key.topic},
                {"role", publisher ? "publish" : "subscribe"},
                {"id", std::to_string(connection.key.id)}, {"schema", std::to_string(connection.schema)}};
            if (publisher) {
                row["active"] = connection.ring_epoch != 0;
            }
            connections.push_back(std::move(row));
        }
        more = !page->next.topic.empty();
        continued["id"] = page->next.id;
        continued["topic"] = page->next.topic;
        continued["role"] = static_cast<std::uint32_t>(page->next.role);
    }
    const auto captured = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto next = more ? continued.dump() : std::string{};
    if (next.size() > query_cursor_bytes) {
        return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::Graph});
    }

    auto text = json{{"apiVersion", graph_api_version}, {"kind", kind}, {"next", next},
        {"complete", !more}, {"capturedAt", captured}, {"atomicSnapshot", false},
        {"modules", std::move(modules)}, {"connections", std::move(connections)}}.dump();
    if (text.size() > query_response_bytes) {
        return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::Graph});
    }
    ready = available(context, deadline);
    if (!ready) {
        return std::unexpected(ready.error());
    }
    return text;
}
}
