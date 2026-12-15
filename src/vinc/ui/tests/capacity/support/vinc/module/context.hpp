#pragma once
#include <vinc/message_bus/message_bus.hpp>
#include <vinc/message_bus/detail/diagnostics_protocol.hpp>
#include <vinc/message_bus/detail/connections_protocol.hpp>
#include <vinc/module/module_info.hpp>
#include <algorithm>
#include <functional>
#include <vinc/message_bus/detail/summary_protocol.hpp>

namespace vinc {
// Script only the transport boundary. Production UI discovery/serialization is
// compiled unchanged; this does not simulate Host, protocol or authority checks.
class Context {
public:
    std::vector<message_bus::TopicDiagnostics> topics;
    std::vector<ModuleInfo> modules;
    std::vector<message_bus::TopicConnection> connections;
    std::size_t inspected = 0;
    std::size_t pages = 0;
    bool alive = true;

    bool living() const {
        return alive;
    }

    Result<message_bus::TopicSummaryPage> query_topic_diagnostics(const message_bus::TopicQuery& query, Deadline) {
        ++pages;
        auto position = message_bus::detail::query_position(query);
        if (!position) {
            return std::unexpected(position.error());
        }
        message_bus::TopicSummaryPage page;
        message_bus::detail::SummaryBudget budget;
        auto item = std::upper_bound(topics.begin(), topics.end(), position->after,
            [](const auto& key, const auto& topic) { return key < topic.name; });
        std::string after;
        std::size_t scanned = 0;
        while (item != topics.end() && scanned < message_bus::detail::query_scan_entries &&
            page.topics.size() < message_bus::detail::query_page_entries) {
            if (item->name.find(query.search) != std::string::npos && (!query.schema || item->schema == query.schema)) {
                if (!budget.admit(item->name.size(), item->publishers.size(), item->subscribers)) {
                    break;
                }

                message_bus::TopicSummary row;
                row.name = item->name;
                row.schema = item->schema;
                row.subscribers = item->subscribers;
                row.lost_messages = item->lost_messages;
                row.oversized_messages = item->oversized_messages;
                for (const auto& publisher : item->publishers) {
                    const auto& stats = publisher.stats;
                    row.publishers.push_back({publisher.id, stats.published, stats.collisions,
                                              stats.current_wait_ns, publisher.ring_epoch});
                }
                page.topics.push_back(std::move(row));
            }

            ++scanned;
            after = item->name;
            ++item;
        }
        if (item != topics.end()) {
            auto next = message_bus::detail::query_cursor(query, "fixture", after);
            if (!next) {
                return std::unexpected(next.error());
            }
            page.next = *next;
        }
        auto encoded = message_bus::detail::encode_summary_page(page);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }

        return message_bus::detail::decode_summary_page(*encoded, query);
    }

    Result<std::optional<message_bus::TopicDiagnostics>> inspect_topic(const std::string& name, Deadline) {
        ++inspected;
        const auto item = std::lower_bound(topics.begin(), topics.end(), name,
            [](const auto& topic, const auto& key) { return topic.name < key; });
        if (item == topics.end() || item->name != name) {
            return std::optional<message_bus::TopicDiagnostics>{};
        }
        message_bus::TopicDiagnosticsPage page;
        page.topics.push_back(*item);
        auto encoded = message_bus::detail::encode_diagnostics(page);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }
        auto decoded = message_bus::detail::decode_diagnostics(*encoded, {});
        if (!decoded) {
            return std::unexpected(decoded.error());
        }
        return std::optional{std::move(decoded->topics.front())};
    }

    Result<ModulePage> list_modules(MID after, Deadline) {
        ModulePage page;
        for (const auto& module : modules) {
            if (module.mid > after) {
                page.modules.push_back(module);
                page.next = module.mid;
                break;
            }
        }
        if (page.modules.empty() || page.next == modules.back().mid) {
            page.next = 0;
        }
        return page;
    }

    Result<message_bus::TopicConnectionsPage> list_topic_connections(
        const message_bus::ConnectionCursor& after, Deadline) {
        message_bus::TopicConnectionsPage page;
        auto item = connections.begin();
        if (!after.topic.empty()) {
            item = std::find_if(connections.begin(), connections.end(),
                [&](const auto& connection) { return connection.key == after; });
            if (item != connections.end()) {
                ++item;
            }
        }
        constexpr std::size_t page_entries = 32;
        while (item != connections.end() && page.connections.size() < page_entries) {
            page.connections.push_back(*item);
            ++item;
        }
        if (item != connections.end()) {
            page.next = page.connections.back().key;
        }
        auto encoded = message_bus::detail::encode_connections(page);
        if (!encoded) {
            return std::unexpected(encoded.error());
        }
        return message_bus::detail::decode_connections(*encoded, after);
    }

    template<class T> Result<message_bus::Subscriber<T>> subscribe(
        const std::string&, message_bus::SubscriberOptions);
};
}
