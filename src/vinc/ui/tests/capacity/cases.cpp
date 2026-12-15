#include <vinc/module/context.hpp>
#include <vinc/ui/detail/topic_monitor.hpp>
#include <vinc/ui/detail/graph.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <limits>
#include <set>
#include <future>
#include <thread>

using namespace vinc;
namespace bus = vinc::message_bus;
namespace bus_detail = vinc::message_bus::detail;
using Json = nlohmann::json;

namespace {
bool check(bool condition, const std::string& description) {
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
    }
    return condition;
}

std::string name(std::size_t index) {
    // Lexically sorted identifiers keep the transport cursor deterministic.
    return "topic/" + std::to_string(100000 + index);
}

void add_topics(Context& context, std::size_t count, bool dense = false) {
    for (std::size_t index = 0; index < count; ++index) {
        bus::TopicDiagnostics topic;
        topic.name = name(index);
        topic.schema = 1;
        const std::size_t publishers = dense ? 32 : 1;
        for (std::size_t publisher_index = 0; publisher_index < publishers; ++publisher_index) {
            bus::PublisherDiagnostics publisher;
            publisher.id = publisher_index + 1;
            publisher.owner = publisher_index + 1;
            publisher.ring_epoch = 1; // This fixture models allocated Eager rings.
            publisher.name = dense ? std::string(256, 'a') : "publisher";
            publisher.stats.effective_slots = 2;
            publisher.stats.requested_slots = 2;
            publisher.stats.max_message_bytes = 64;
            publisher.stats.published = UINT64_MAX;
            publisher.stats.total_wait_ns = UINT64_MAX;
            publisher.stats.longest_wait_ns = UINT64_MAX;
            publisher.stats.shared_bytes = UINT64_MAX;
            topic.publishers.push_back(std::move(publisher));
        }
        context.topics.push_back(std::move(topic));
    }
}

Result<std::string> read_monitor(ui::detail::TopicMonitor& monitor, const ui::detail::Query& query) {
    auto response = std::async(std::launch::async, [&] { return monitor.read(query); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{12};
    while (response.wait_for(std::chrono::milliseconds{0}) != std::future_status::ready) {
        monitor.poll();
        if (std::chrono::steady_clock::now() >= deadline) {
            monitor.stop();
            return std::unexpected(Error{ui::ErrorCode::Timeout, ui::ErrorOperation::InspectTopics});
        }
        std::this_thread::yield();
    }
    return response.get();
}

bool monitor_case(std::string_view scenario) {
    Context context;
    const bool large_count = scenario == "monitor_count" || scenario == "preview_unlisted";
    const bool dense = scenario == "monitor_bytes";
    add_topics(context, large_count ? 4001 : (dense ? 256 : 2), dense);
    ui::detail::TopicMonitor monitor(context);
    ui::detail::Query query;
    if (scenario.starts_with("preview")) {
        query.kind = ui::detail::QueryKind::Preview;
        query.topic = context.topics.back().name;
        auto result = read_monitor(monitor, query);
        return check(result && Json::parse(*result).at("state") == "unknown" && context.inspected == 1,
            "unlisted preview performs exactly one lookup and reports unknown schema");
    }
    std::set<std::string> visited;
    std::size_t rows = 0;
    std::size_t bytes = 0;
    do {
        const auto pages_before = context.pages;
        const auto inspected_before = context.inspected;
        auto result = read_monitor(monitor, query);
        if (!check(context.pages == pages_before + 1 && context.inspected == inspected_before,
                   "a page uses exactly one batch and no individual lookups")) {
            return false;
        }
        if (!check(static_cast<bool>(result), "bounded monitor page")) {
            return false;
        }
        auto page = Json::parse(*result);
        rows += page["topics"].size();
        bytes += result->size();
        query.cursor = page["next"].get<std::string>();
        for (const auto& row : page["topics"]) {
            if (!check(row["status"] == "green" && row["hz"].is_null() && row["lost"] == "0" &&
                       row.at("active_publishers") == row.at("publisher_count") &&
                       row.at("publishers").size() == row.at("publisher_count") &&
                       row.at("publishers").at(0).at("collisions") == "0" &&
                       !row.at("publishers").at(0).contains("mid"), "bounded first sample without details")) {
                return false;
            }

            // Exercise the exact endpoint separately from the page workload.
            ui::detail::Query diagnostic;
            diagnostic.kind = ui::detail::QueryKind::Diagnostics;
            diagnostic.topic = row["name"].get<std::string>();
            if (!check(visited.insert(diagnostic.topic).second, "no duplicate Topic rows")) {
                return false;
            }
            auto sample = read_monitor(monitor, diagnostic);
            if (!check(sample && Json::parse(*sample)["state"] == "ready", "exact diagnostics")) {
                return false;
            }
            bytes += sample->size();
        }
    } while (!query.cursor.empty());
    std::cout << "rows=" << rows << " total_bytes=" << bytes << " inspected=" << context.inspected << '\n';
    if (!check(rows == context.topics.size(), "all Topics traversed without total limit")) {
        return false;
    }
    if (large_count && !check(context.pages == 251, "4001 sparse rows traverse in 251 batches")) {
        return false;
    }

    ui::detail::Query exact;
    exact.kind = ui::detail::QueryKind::Diagnostics;
    exact.topic = context.topics.front().name;
    context.topics.front().publishers.back().id += 100;
    auto observed = read_monitor(monitor, exact);
    if (!check(observed && Json::parse(*observed)["topic"]["hz"].is_null(), "new or evicted history starts unmeasured")) {
        return false;
    }
    context.topics.front().schema = 2;
    auto recreated = read_monitor(monitor, exact);
    if (!check(recreated && Json::parse(*recreated)["topic"]["hz"].is_null(), "new schema resets history")) {
        return false;
    }
    context.topics.erase(context.topics.begin());
    auto missing = read_monitor(monitor, exact);
    if (!check(missing && Json::parse(*missing)["state"] == "missing", "removed Topic is absent")) {
        return false;
    }
    monitor.stop();
    auto stopped = monitor.read(exact);
    return check(!stopped && stopped.error().is(ui::ErrorCode::Closing), "shutdown rejects later queries");
}

bool graph_case(std::string_view scenario) {
    Context context;
    const std::size_t modules = scenario == "graph_modules" ? 257 : 1;
    std::size_t connections = 2;
    if (scenario == "graph_connections") {
        connections = 16385;
    } else if (scenario == "graph_bytes") {
        connections = 16384;
    } else if (scenario == "graph_topics") {
        connections = 1025;
    }
    for (std::size_t index = 0; index < modules; ++index) {
        ModuleInfo module;
        module.mid = index + 1;
        module.name = "module" + std::to_string(index);
        module.module_type = "fixture";
        context.modules.push_back(std::move(module));
    }
    for (std::size_t index = 0; index < connections; ++index) {
        bus::TopicConnection connection;
        connection.mid = 1;
        connection.schema = 1;
        const bool grouped = scenario == "graph_connections" || scenario == "graph_bytes";
        connection.key.topic = name(index / (grouped ? 32 : 1));
        if (scenario == "graph_bytes") {
            // Quotes are allowed in Topic names; JSON escaping makes this a
            // byte-budget case below every count ceiling, not a huge input page.
            connection.key.topic.resize(256, '"');
        }
        connection.key.role = bus::ConnectionRole::Publisher;
        connection.ring_epoch = 1;
        connection.key.id = index + 1;
        context.connections.push_back(std::move(connection));
    }
    std::size_t module_rows = 0;
    std::size_t connection_rows = 0;
    std::size_t total_bytes = 0;
    for (const auto kind : {ui::detail::QueryKind::Modules, ui::detail::QueryKind::Connections}) {
        ui::detail::Query query;
        query.kind = kind;
        do {
            auto result = ui::detail::collect_graph(context, query, "test-generation",
                std::chrono::steady_clock::now() + std::chrono::seconds{5});
            if (!check(static_cast<bool>(result), "bounded graph page succeeds")) {
                return false;
            }
            const auto page = Json::parse(*result);
            module_rows += page["modules"].size();
            connection_rows += page["connections"].size();
            total_bytes += result->size();
            const auto next = page["next"].get<std::string>();
            if (!check(next.empty() || next != query.cursor, "graph cursor advances")) {
                return false;
            }
            if (!next.empty()) {
                auto stale = query;
                stale.cursor = next;
                auto rejected = ui::detail::collect_graph(context, stale, "another-generation",
                    std::chrono::steady_clock::now() + std::chrono::seconds{5});
                if (!check(!rejected && rejected.error().is(ui::ErrorCode::InvalidArgument), "old generation cursor rejected")) {
                    return false;
                }
            }
            query.cursor = next;
        } while (!query.cursor.empty());
    }
    std::cout << "modules=" << module_rows << " connections=" << connection_rows << " bytes=" << total_bytes << '\n';
    return check(module_rows == modules && connection_rows == connections, "all graph rows traverse beyond former limits");
}

class Names final : public vinc::detail::ResourceNames {
public:
    std::vector<std::string> issued;
    std::set<std::string> pending;
    bool fail_second = true;
    std::string occupied_payload;

    Result<std::string> reserve() override {
        if (fail_second && issued.size() == 1) {
            return std::unexpected(Error{bus::ErrorCode::ResourceExhausted, bus::ErrorOperation::Advertise});
        }
        auto value = bus_detail::shared_name('t');
        if (issued.size() == 1 && !occupied_payload.empty()) {
            value = occupied_payload;
        }
        issued.push_back(value);
        pending.insert(value);
        return value;
    }

    Result<void> retire(std::string_view value) override {
        pending.erase(std::string(value));
        return {};
    }
};

bool cleanup_case() {
    auto names = std::make_shared<Names>();
    bus_detail::Descriptor descriptor;
    descriptor.id = 1;
    descriptor.owner = 1;
    descriptor.schema = 1;
    descriptor.slots = 2;
    descriptor.readers = 1;
    descriptor.bytes = 64;
    bus_detail::RegistrationCleanupFailure cleanup;
    auto failed = bus_detail::RingBuffer::create(descriptor, names, cleanup);
    if (!check(!failed && names->pending.empty(), "second reservation failure retires first reservation")) {
        return false;
    }
    names->fail_second = false;
    {
        auto created = bus_detail::RingBuffer::create(descriptor, names, cleanup);
        if (!check(static_cast<bool>(created), "native allocation succeeds after injected failure")) {
            return false;
        }
    }
    if (!check(names->pending.empty(), "ring destruction retires native names")) {
        return false;
    }
    for (const auto& issued : names->issued) {
        auto opened = osal::SharedMemory::open(issued, osal::SharedMemoryAccess::ReadOnly);
        if (!check(!opened && opened.error().is(osal::ErrorCode::NotFound),
                "retired name cannot be opened: " + issued)) {
            return false;
        }
    }
    return true;
}

bool native_failure_case() {
    const auto occupied_name = bus_detail::shared_name('f');
    auto occupied = osal::SharedMemory::create(occupied_name, 64);
    if (!check(static_cast<bool>(occupied), "prepare occupied payload name")) {
        return false;
    }
    auto names = std::make_shared<Names>();
    names->fail_second = false;
    names->occupied_payload = occupied_name;
    bus_detail::Descriptor descriptor;
    descriptor.id = 1;
    descriptor.owner = 1;
    descriptor.schema = 1;
    descriptor.slots = 2;
    descriptor.readers = 1;
    descriptor.bytes = 64;
    bus_detail::RegistrationCleanupFailure cleanup;
    auto created = bus_detail::RingBuffer::create(descriptor, names, cleanup);
    bool passed = check(!created, "native payload collision must fail");
    passed &= check(names->pending.empty(), "failed native create retires confirmed-clean reservations");
    if (!created) {
        const auto& error = created.error();
        std::cout << "native_failure=" << error_to_string(error) << '\n';
        passed &= check(error.is(bus::ErrorCode::Io) && error.is_operation(bus::ErrorOperation::CreatePayload),
            "failure occurred at payload creation, not an earlier setup step");
        const Error expected(osal::ErrorCode::AlreadyExists, osal::ErrorOperation::CreateSharedMemory);
        const bool collision = std::any_of(error.causes().begin(), error.causes().end(),
            [&](const auto& cause) {
                return cause.domain == expected.domain && cause.code == expected.code &&
                    cause.operation == expected.operation;
            });
        passed &= check(collision, "native exclusive-create collision retained in cause chain");
    }
    {
        auto foreign = osal::SharedMemory::open(occupied_name, osal::SharedMemoryAccess::ReadOnly);
        passed &= check(static_cast<bool>(foreign), "failed exclusive create preserves existing object");
        auto own = osal::SharedMemory::open(names->issued.front(), osal::SharedMemoryAccess::ReadOnly);
        passed &= check(!own && own.error().is(osal::ErrorCode::NotFound), "created control object removed");
    }
    auto closed = occupied->close();
    passed &= check(static_cast<bool>(closed), "release fixture handle");
    auto removed = osal::SharedMemory::unlink_name(occupied_name);
    passed &= check(removed || removed.error().is(osal::ErrorCode::Unsupported), "remove fixture POSIX name");
    return passed;
}

bool budget_case(std::string_view scenario) {
    bus::Limits limits;
    if (scenario == "budget_default") {
        std::cout << "default_bytes=" << limits.max_shared_bytes << '\n';
        return check(limits.max_shared_bytes == 0, "default aggregate quota must be disabled");
    }
    if (scenario == "budget_zero") {
        limits.max_shared_bytes = 0;
        auto manager = bus_detail::BusManager::create(limits);
        if (!manager) {
            std::cout << "error=" << error_to_string(manager.error()) << '\n';
        }
        return check(static_cast<bool>(manager), "zero aggregate quota must create a usable manager");
    }
    bus_detail::PublisherDefaults settings;
    if (scenario == "budget_independent") {
        limits.max_shared_bytes = 1024;
        auto valid = bus_detail::validate_publisher_defaults(settings, limits);
        if (!valid) {
            std::cout << "error=" << error_to_string(valid.error()) << '\n';
        }
        return check(static_cast<bool>(valid), "valid publisher dimensions must not be repaired due to quota");
    }
    limits.max_shared_bytes = UINT64_MAX;
    settings.slots = 65536;
    settings.max_message_bytes = UINT64_MAX;
    auto alignment = bus_detail::validate_publisher_defaults(settings, limits);
    if (!check(!alignment && alignment.error().is(bus::ErrorCode::InvalidArgument),
            "alignment overflow rejected before allocation")) {
        return false;
    }
    settings.max_message_bytes = UINT64_MAX / settings.slots + 1;
    auto multiply = bus_detail::validate_publisher_defaults(settings, limits);
    if (!check(!multiply && multiply.error().is(bus::ErrorCode::ResourceExhausted),
            "multiplication overflow rejected before allocation")) {
        return false;
    }
    settings.slots = 2;
    settings.max_message_bytes = 64;
    auto valid = bus_detail::validate_publisher_defaults(settings, limits);
    return check(static_cast<bool>(valid), "valid small dimensions still accepted");
}
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Expected one case name\n";
        return 2;
    }
    const std::string_view scenario = argv[1];
    bool passed = false;
    if (scenario.starts_with("monitor") || scenario.starts_with("preview")) {
        passed = monitor_case(scenario);
    } else if (scenario.starts_with("graph")) {
        passed = graph_case(scenario);
    } else if (scenario == "cleanup") {
        passed = cleanup_case();
    } else if (scenario == "native_failure") {
        passed = native_failure_case();
    } else {
        passed = budget_case(scenario);
    }
    return passed ? 0 : 1;
}
