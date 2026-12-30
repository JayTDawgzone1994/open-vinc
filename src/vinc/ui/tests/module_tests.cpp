#include "../../../../tests/support/manager.hpp"
#include <vinc/osal/path.hpp>
#include <vinc/osal/socket.hpp>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
constexpr auto operation_budget = std::chrono::seconds{15};
constexpr auto observe_interval = std::chrono::milliseconds{20};
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

void check(bool condition, const char* text) {
    if (!condition) {
        throw std::runtime_error(text);
    }
}

template <class T> T take(vinc::Result<T> result) {
    if (!result) {
        throw std::runtime_error(vinc::error_to_string(result.error()));
    }

    return std::move(*result);
}

void take(vinc::Result<void> result) {
    if (!result) {
        throw std::runtime_error(vinc::error_to_string(result.error()));
    }
}

httplib::Headers authorize(httplib::Client& client) {
    const auto response = client.Get("/api/session", httplib::Headers{{"X-Vinc-UI", "1"}});
    check(response && response->status == 200, "browser capability bootstrap");
    const auto data = Json::parse(response->body);
    return {{"Authorization", "Bearer " + data.at("token").get<std::string>()}};
}

template<class Predicate> Json wait_json(httplib::Client& client, const httplib::Headers& headers,
                                       const std::string& path, Predicate predicate) {
    const auto deadline = Clock::now() + operation_budget;
    std::string last;
    do {
        const auto response = client.Get(path, headers);
        check(response && response->status == 200, "authorized topic request");
        auto data = Json::parse(response->body);
        last = response->body;
        if (predicate(data)) {
            return data;
        }
        std::this_thread::sleep_for(observe_interval);
    } while (Clock::now() < deadline);

    throw std::runtime_error("topic observation deadline: " + path + " last=" + last.substr(0, 4096));
}

std::string query_escape(const std::string& value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    for (const unsigned char byte : value) {
        encoded += '%';
        encoded += hex[byte >> 4];
        encoded += hex[byte & 15];
    }
    return encoded;
}

template<class Predicate> Json wait_topic(httplib::Client& client, const httplib::Headers& headers,
                                         const std::string& name, Predicate predicate) {
    const auto data = wait_json(client, headers, "/api/topics/diagnostics?api=4&topic=" + query_escape(name),
        [&](const auto& value) {
            return value.at("state") == "ready" && predicate(value.at("topic"));
        });
    return data.at("topic");
}

Json read_graph(httplib::Client& client, const httplib::Headers& headers, const std::string& visibility = "all") {
    Json result{{"apiVersion", 6}, {"atomicSnapshot", false}, {"modules", Json::array()}, {"connections", Json::array()}};
    for (const std::string kind : {"modules", "connections"}) {
        const auto base = "/api/graph?api=6&kind=" + kind + "&visibility=";
        std::string cursor;
        do {
            const auto response = client.Get(base + visibility + "&cursor=" + query_escape(cursor), headers);
            check(response && response->status == 200, "graph page HTTP result");
            const auto page = Json::parse(response->body);
            check(page["apiVersion"] == 6 && page["kind"] == kind, "graph page version");
            for (const auto& row : page[kind]) {
                result[kind].push_back(row);
            }
            const auto next = page["next"].get<std::string>();
            check(next.empty() || next != cursor, "graph page advances");
            if (visibility == "in_use" && cursor.empty() && !next.empty()) {
                const auto mismatch = client.Get(base + "subscribed&cursor=" + query_escape(next), headers);
                check(mismatch && mismatch->status == 400, "Graph cursor binds visibility");
            }
            cursor = next;
        } while (!cursor.empty());
    }
    return result;
}

void dedicated_pages(vinc::ModuleManager& manager, httplib::Client& client, const httplib::Headers& headers) {
    const std::string sender(128, 'A');
    const std::string prefix = "!/" + sender + "/" + std::string(128, 'B') + "/" + std::string(254, '\x01');
    const auto source = take(manager.start_module("uiGraphSource", {sender, "dedicated"}));
    take(manager.wait_running(source, Clock::now() + operation_budget));
    const auto graph = read_graph(client, headers);
    std::set<std::string> expected;
    for (const auto& row : graph.at("connections")) {
        if (row.at("mid") == std::to_string(source)) {
            const auto name = row.at("topic").get<std::string>();
            check(name.size() == 516 && name.starts_with(prefix) && expected.insert(name).second,
                  "escaped graph key duplicated or truncated");
        }
    }
    check(expected.size() == 33, "maximum-length graph keys missing");

    std::set<std::string> seen;
    std::string cursor;
    do {
        // Topic cursors are hexadecimal. Like the browser, encode the search
        // bytes but leave unreserved cursor characters intact.
        auto page = wait_json(client, headers, "/api/topics?api=4&visibility=all&search=" + query_escape(prefix) + "&cursor=" + cursor,
            [](const auto& data) { return data.at("apiVersion") == 4; });
        for (const auto& topic : page.at("topics")) {
            check(seen.insert(topic.at("name").get<std::string>()).second, "duplicate summary key");
        }
        const auto next = page.at("next").get<std::string>();
        check(next.empty() || next != cursor, "Topic page failed to advance");
        if (cursor.empty() && !next.empty()) {
            const auto mismatch = client.Get("/api/topics?api=4&visibility=in_use&search=" +
                query_escape(prefix) + "&cursor=" + next, headers);
            check(mismatch && mismatch->status == 400, "Topic cursor binds visibility");
        }
        cursor = next;
    } while (!cursor.empty());

    check(seen == expected, "Topic pages differ from Module Graph");
    const auto last = wait_topic(client, headers, *expected.rbegin(), [](const auto& topic) {
        return topic.at("active_publishers") == 0 && topic.at("subscribers") == 0;
    });
    check(last.at("name") == *expected.rbegin(), "long exact lookup lost the final key");
    take(manager.stop_module(source, Clock::now() + operation_budget));
}

const Json& graph_module(const Json& snapshot, vinc::MID mid) {
    for (const auto& module : snapshot.at("modules")) {
        if (module.at("mid") == std::to_string(mid)) {
            return module;
        }
    }
    throw std::runtime_error("Module missing from Graph");
}

void graph(vinc::ModuleManager& manager, httplib::Client& client, const char* source) {
    auto unauthorized = client.Get("/api/graph");
    check(unauthorized && unauthorized->status == 401, "graph requires browser capability");
    const auto headers = authorize(client);
    take(manager.register_module_type({"uiGraphSource", std::filesystem::absolute(source), {}}));
    dedicated_pages(manager, client, headers);
    std::vector<vinc::MID> modules;
    constexpr unsigned isolated_modules = 9; // Force Module query pagination, not only Bus pagination.
    for (unsigned index = 0; index < isolated_modules; ++index) {
        const auto mid = take(manager.start_module("uiGraphSource", {"isolated" + std::to_string(index), "empty"}));
        take(manager.wait_running(mid, Clock::now() + operation_budget));
        modules.push_back(mid);
    }
    const auto source_mid = take(manager.start_module("uiGraphSource"));
    take(manager.wait_running(source_mid, Clock::now() + operation_budget));
    auto snapshot = read_graph(client, headers);
    check(snapshot["apiVersion"] == 6 && snapshot["atomicSnapshot"] == false, "graph consistency contract");
    check(snapshot["modules"].size() >= isolated_modules + 2, "isolated Modules and multiple Module pages retained");
    for (const auto mid : modules) {
        const auto& isolated = graph_module(snapshot, mid);
        check(isolated.at("ready") == true && isolated.at("health") == "unknown" &&
              isolated.at("reason").is_null() && isolated.at("changedAgoMs").is_null() &&
              isolated.at("current") == false, "Running never implies a health report");
    }
    const auto& running = graph_module(snapshot, source_mid);
    check(running.at("ready") == true && running.at("current") == true &&
          running.at("health") == "healthy" && running.at("reason") == "等待來源 <input>\n\"ready\"" &&
          running.at("changedAgoMs").is_string(), "Module health and UTF-8 reason through real Context");

    unsigned publishers = 0;
    unsigned subscribers = 0;
    unsigned orphan = 0;
    for (const auto& connection : snapshot["connections"]) {
        if (connection["topic"] == "graph/shared") {
            check(connection["mid"] == std::to_string(source_mid), "authenticated owner MID");
            if (connection["role"] == "publish") {
                ++publishers;
            } else {
                ++subscribers;
            }
        } else if (connection["topic"] == "graph/noPublisher") {
            ++orphan;
        }
    }
    check(publishers == 2 && subscribers == 40 && orphan == 1, "all roles and registrations across same-topic pages");
    const auto in_use = read_graph(client, headers, "in_use");
    for (const auto mid : modules) {
        graph_module(in_use, mid);
    }

    check(in_use.at("connections").size() == publishers + subscribers &&
          std::ranges::all_of(in_use.at("connections"), [](const Json& link) {
              return link.at("topic") == "graph/shared";
          }), "In Use retains both sides across pages, without the waiting Subscriber");
    const auto subscribed = read_graph(client, headers, "subscribed");
    check(subscribed.at("connections") == snapshot.at("connections"),
          "Subscribed includes the Topic waiting for its Publisher");
    for (const std::string mode : {"in_use", "subscribed"}) {
        const auto list = wait_json(client, headers, "/api/topics?api=4&search=graph%2F&visibility=" + mode,
            [](const auto& page) { return page.at("complete") == true; });
        const auto& topics = list.at("topics");
        const bool waiting = mode == "subscribed";
        check(topics.size() == (waiting ? 2 : 1) && topics.back().at("name") == "graph/shared" &&
              topics.back().at("publisher_count") == publishers && topics.back().at("subscribers") == subscribers,
              "Topic Monitor registration counts agree with Graph");
        if (waiting) {
            check(topics.front().at("name") == "graph/noPublisher" &&
                  topics.front().at("publisher_count") == 0, "Subscribed includes waiting row");
        }
    }

    take(manager.stop_module(source_mid, Clock::now() + operation_budget));
    const auto retired = read_graph(client, headers);
    for (const auto& connection : retired["connections"]) {
        check(connection["mid"] != std::to_string(source_mid), "no retired Module connections");
    }
    // The diagnostic pages keep history intact. The browser filters only
    // after validation so it can still advance through a page of old MIDs.
    const auto& stopped = graph_module(retired, source_mid);
    check(stopped.at("state") == static_cast<unsigned>(vinc::ModuleState::Stopped) &&
          stopped.at("ready") == false && stopped.at("current") == false &&
          stopped.at("health") == "healthy" && stopped.at("reason") == running.at("reason") &&
          stopped.at("changedAgoMs").is_string(), "stopped Module retains its last report as non-current");
    for (const auto mid : modules) {
        take(manager.stop_module(mid, Clock::now() + operation_budget));
    }
    std::cout << "Graph: real Context, pagination, owner IDs, isolated Modules and retirement passed\n";
}

void lazy_preview(vinc::ModuleManager& manager, std::uint64_t sender, httplib::Client& client,
                  const httplib::Headers& headers) {
    const auto listed = wait_json(client, headers, "/api/topics?api=4&visibility=all&search=ui%2Flazy", [](const auto& page) {
        return page.at("topics").size() == 1;
    });
    const auto& row = listed.at("topics").at(0);
    check(row.at("status") == "idle" && row.at("hz").is_null() && row.at("publisher_count") == 1 &&
          row.at("active_publishers") == 0, "idle Lazy registration in list");

    const auto check_graph = [&](bool active) {
        const auto in_use = read_graph(client, headers, "in_use");
        const auto count = std::ranges::count_if(in_use.at("connections"), [](const Json& link) {
            return link.at("topic") == "ui/lazy";
        });
        check(count == (active ? 2 : 0), "In Use follows preview demand without creating its own subscription");
        const auto page = wait_json(client, headers, "/api/topics?api=4&visibility=in_use&search=ui%2Flazy",
            [](const auto& data) { return data.at("complete") == true; });
        check(page.at("topics").size() == (active ? 1 : 0), "Topic Monitor agrees about Lazy demand");
        const auto graph = read_graph(client, headers);
        for (const auto& link : graph.at("connections")) {
            if (link.at("topic") == "ui/lazy" && link.at("role") == "publish") {
                check(link.at("active") == active, "Graph writer allocation");
                return;
            }
        }
        throw std::runtime_error("Lazy Publisher missing from Graph");
    };
    check_graph(false);
    const auto idle = [](const auto& topic) {
        return topic.at("status") == "idle" && topic.at("subscribers") == 0;
    };
    const auto initial = wait_topic(client, headers, "ui/lazy", idle);
    const auto id = initial.at("publishers").at(0).at("id");
    const std::string path = "/api/topics/preview?api=4&topic=ui%2Flazy";
    wait_json(client, headers, path, [](const auto& data) {
        return data.at("state") == "empty";
    });
    wait_topic(client, headers, "ui/lazy", [](const auto& topic) {
        return topic.at("subscribers") == 1 && topic.at("active_publishers") == 1;
    });
    check_graph(true);
    const auto deadline = Clock::now() + operation_budget;
    while (take(manager.command(sender, {"lazy"}, deadline)).return_code != 0) {
        check(Clock::now() < deadline, "Lazy writer did not activate");
        std::this_thread::sleep_for(observe_interval);
    }
    wait_json(client, headers, path, [](const auto& data) {
        return data.at("state") == "ready";
    });

    // Stop requesting previews. Diagnostic polling must not renew the Reader.
    const auto retired = wait_topic(client, headers, "ui/lazy", idle);
    check(retired.at("hz").is_null() && retired.at("publishers").at(0).at("id") == id,
          "preview expiry keeps the registration without a measured rate");
    check_graph(false);
}

void dedicated_metadata(httplib::Client& client, const httplib::Headers& headers) {
    const std::string key = "!/previewSource/ui/private/image";
    const auto listed = wait_json(client, headers, "/api/topics?api=4&visibility=all&search=" + query_escape(key), [](const auto& page) {
        return page.at("topics").size() == 1;
    });
    check(listed.at("topics").front().at("name") == key, "dedicated key missing from Topic Monitor");
    const auto graph = read_graph(client, headers);
    check(std::ranges::any_of(graph.at("connections"), [&](const Json& row) {
        return row.at("topic") == key && row.at("role") == "publish" && row.at("active") == false;
    }), "dedicated key missing from Module Graph");
    const auto response = client.Get("/api/topics/preview?api=4&topic=" + query_escape(key), headers);
    check(response && response->status == 400, "dedicated preview rejected before subscription");
    const auto row = wait_topic(client, headers, key, [](const auto& topic) {
        return topic.at("status") == "idle" && topic.at("subscribers") == 0;
    });
    check(row.at("publishers").at(0).at("reader_timeouts") == "0", "reader timeout telemetry");
}

void monitor(vinc::ModuleManager& manager, httplib::Client& client, const char* source, const char* helper) {
    auto unauthorized = client.Get("/api/topics");
    check(unauthorized && unauthorized->status == 401, "diagnostics require capability");
    const auto headers = authorize(client);
    const auto duplicate = client.Get("/api/topics/preview?api=4&topic=a&topic=b", headers);
    check(duplicate && duplicate->status == 400, "ambiguous preview query rejected");
    const auto missing = client.Get("/api/topics/preview", headers);
    check(missing && missing->status == 400, "missing topic rejected");
    const auto embedded_null = client.Get("/api/topics/preview?api=4&topic=a%00b", headers);
    check(embedded_null && embedded_null->status == 400, "embedded NUL topic rejected");
    auto foreign_headers = headers;
    foreign_headers.emplace("Origin", "http://attacker.example");
    const auto foreign = client.Get("/api/topics", foreign_headers);
    check(foreign && foreign->status == 403, "bearer capability does not bypass origin checks");
    take(manager.register_module_type({"uiTopicSource", std::filesystem::absolute(source), {}}));
    const auto sender = take(manager.start_module("uiTopicSource"));
    take(manager.wait_running(sender, Clock::now() + operation_budget));
    dedicated_metadata(client, headers);
    lazy_preview(manager, sender, client, headers);
    check(take(manager.command(sender, {}, Clock::now() + operation_budget)).return_code == 0, "publish known message");
    auto known = wait_topic(client, headers, "ui/preview", [](const auto& topic) {
        return topic.at("publishers").size() == 1;
    });
    const auto listed = wait_json(client, headers, "/api/topics?api=4&visibility=all&search=ui%2Fpreview", [](const auto& data) {
        return data.at("topics").size() == 1;
    });
    check(listed["apiVersion"] == 4 && listed["topics"][0]["name"] == "ui/preview" &&
          listed["complete"] == true, "real Host filtered Topic page");
    check(listed["policy"]["sample_ms"] == 1000 && listed["policy"]["preview_ms"] == 500,
          "configured sampling policy delivered");
    const auto& row = listed.at("topics").at(0);
    check(row.at("publisher_count") == 1 && row.at("active_publishers") == 1 &&
          row.at("publishers").size() == 1 && row.at("publishers").at(0).at("active") == true &&
          row.at("publishers").at(0).at("id") == known.at("publishers").at(0).at("id") &&
          !row.at("publishers").at(0).contains("mid") && row.at("status") == "green" &&
          row.at("lost") == "0" && row.at("subscribers") == 0, "page includes live summary without details");
    const auto schema = listed["topics"][0]["schema"].get<std::string>();
    for (const std::string mode : {"subscribed", "in_use"}) {
        const auto inactive = wait_json(client, headers, "/api/topics?api=4&search=ui%2Fpreview&visibility=" + mode,
            [](const auto& page) { return page.at("complete") == true; });
        check(inactive.at("topics").empty(), "allocated Eager Publisher alone does not imply use");
    }

    const auto typed = wait_json(client, headers, "/api/topics?api=4&visibility=all&schema=" + schema, [](const auto& data) {
        return !data.at("topics").empty();
    });
    check(std::ranges::any_of(typed.at("topics"), [](const Json& topic) {
        return topic.at("name") == "ui/preview";
    }), "schema filter includes the Eager source alongside Lazy registrations");
    const auto absent = wait_json(client, headers, "/api/topics?api=4&visibility=all&search=not-registered", [](const auto& data) {
        return data.at("complete") == true;
    });
    check(absent["topics"].empty(), "completed empty search is explicit");
    check(known["type"] == "UserExampleFrame" && known["known_type"] == true, "compiled type resolved");
    check(known["publishers"][0]["mid"] == std::to_string(sender), "publisher MID preserved");
    const auto preview = wait_json(client, headers, "/api/topics/preview?api=4&topic=ui%2Fpreview", [](const auto& data) {
        return data.at("state") == "ready";
    });
    check(preview["publisher"] == "previewSource" && preview["text"].get<std::string>().find("sequence: 42") != std::string::npos,
        "real shared-memory message decoded and framework publisher preserved");
    check(preview["text"].get<std::string>().find("<script>plain text</script>") != std::string::npos,
        "message text returned as data");
    check(take(manager.command(sender, {}, Clock::now() + operation_budget)).return_code == 0, "publish another sample");
    wait_topic(client, headers, "ui/preview", [](const auto& topic) {
        return topic.at("hz").is_number() && topic.at("hz").template get<double>() > 0;
    });

    wait_topic(client, headers, "ui/preview", [](const auto& topic) {
        return topic.at("subscribers") == 0;
    });
    take(manager.register_module_type({"messageBusTest", std::filesystem::absolute(helper), {}}));
    const auto writer = take(manager.start_module("messageBusTest", {"--name", "writer", "pub", "ui/collision", "2", "4096"}));
    const auto reader = take(manager.start_module("messageBusTest", {"--name", "reader", "sub", "ui/collision"}));
    take(manager.wait_running(writer, Clock::now() + operation_budget));
    take(manager.wait_running(reader, Clock::now() + operation_budget));
    for (const auto* value : {"1", "2", "3"}) {
        check(take(manager.command(writer, {"push", value}, Clock::now() + operation_budget)).return_code == 0, "fill two-slot ring");
    }
    check(take(manager.command(reader, {"next"}, Clock::now() + operation_budget)).return_code == 2, "slow reader skips overwritten record");
    auto lost = wait_topic(client, headers, "ui/collision", [](const auto& topic) {
        return topic.at("lost") == "1";
    });
    check(lost["known_type"] == false, "unknown schema still has diagnostics");
    const auto unknown = wait_json(client, headers, "/api/topics/preview?api=4&topic=ui%2Fcollision", [](const auto& value) {
        return value.at("state") == "unknown";
    });
    check(unknown["state"] == "unknown", "unknown type is not dynamically interpreted");
    check(take(manager.command(reader, {"pin"}, Clock::now() + operation_budget)).return_code == 0, "pin real reader lease");
    check(take(manager.command(writer, {"push", "4"}, Clock::now() + operation_budget)).return_code == 0, "write unprotected slot");
    auto blocked = std::async(std::launch::async, [&] {
        return manager.command(writer, {"push", "5"}, Clock::now() + operation_budget);
    });
    auto red = wait_topic(client, headers, "ui/collision", [](const auto& topic) {
        return topic.at("status") == "red";
    });
    check(red["publishers"][0]["collisions"] == "1", "collision event, not poll count");
    const auto collision_page = client.Get("/api/topics?api=4&visibility=all&search=ui%2Fcollision", headers);
    // Release the protected Reader before asserting on the sampled page.
    check(take(manager.command(reader, {"unpin"}, Clock::now() + operation_budget)).return_code == 0, "release reader protection");
    check(take(blocked.get()).return_code == 0, "writer completes after release");
    check(collision_page && collision_page->status == 200, "read page during writer wait");
    const auto sampled = Json::parse(collision_page->body).at("topics").at(0);
    check(sampled.at("status") == "red" && sampled.at("lost") == "1" &&
          sampled.at("publishers").at(0).at("collisions") == "1", "shared loss and collision visible on page");
    wait_topic(client, headers, "ui/collision", [](const auto& topic) {
        return topic.at("status") == "yellow";
    });
    wait_topic(client, headers, "ui/collision", [](const auto& topic) {
        return topic.at("status") == "green";
    });
    take(manager.stop_module(reader, Clock::now() + operation_budget));
    wait_topic(client, headers, "ui/collision", [](const auto& topic) {
        return topic.at("subscribers") == 0 && topic.at("lost") == "1";
    });
    take(manager.stop_module(writer, Clock::now() + operation_budget));
    take(manager.stop_module(sender, Clock::now() + operation_budget));
    std::cout << "Topic Monitor: real payload, Hz, shared loss, collision red/yellow/green and retirement passed\n";
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 6, "plugin, assets and topic fixture arguments");
        auto manager = take(vinc::test::create_manager());
        vinc::ModuleType type{"webUi", std::filesystem::absolute(argv[1]), {}};
        type.policy.stop_timeout = vinc::config::ui_stop_timeout;
        vinc::detail::SystemModuleOptions system;
        system.name = "ui";
        system.enabled = true;
        take(vinc::detail::ManagerAccess::register_system_module(*manager, type, system));
        check(manager->get_active_module_names().empty(), "registered UI does not auto-start");
        auto output = take(manager->output_hub().subscribe());
        const auto root = take(vinc::osal::path_to_utf8(std::filesystem::absolute(argv[2])));
        const auto mid = take(vinc::detail::ManagerAccess::start_system_module(
            *manager, "webUi", {"--root", root, "--port", "0"}));
        take(manager->wait_started(mid));
        std::string trace;
        const auto deadline = std::chrono::steady_clock::now() + operation_budget;
        const std::string prefix = "http://127.0.0.1:";
        while (trace.find(prefix) == std::string::npos) {
            for (const auto& event : output.take().events) {
                trace += event->bytes;
            }

            check(std::chrono::steady_clock::now() < deadline, "UI startup output observed");
            std::this_thread::sleep_for(observe_interval);
        }

        const auto port = std::stoi(trace.substr(trace.find(prefix) + prefix.size()));
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(operation_budget);
        const auto response = client.Get("/api/ui");
        check(response && response->status == 200, "ModuleHost serves HTTP");
        const auto parameters = take(vinc::detail::ManagerAccess::read_params(*manager, {"ui.port"}));
        const auto& port_entry = parameters.at("ui.port");
        check(take(port_entry.get<std::uint16_t>()) == 0, "UI CLI overrides live Param");
        check(std::get<std::uint16_t>(port_entry.default_value) == 31411, "UI default stays fixed");
        check(port_entry.restart_hint == vinc::param::RestartHint::Module &&
              port_entry.permission == vinc::param::Permission::Limited, "ordinary UI owner contract");
        check(take(manager->command(mid, {"status"}, deadline)).return_code == 0, "Shell hook works through pump");
        monitor(*manager, client, argv[3], argv[4]);
        graph(*manager, client, argv[5]);
        auto reservation = take(vinc::osal::Socket::open(vinc::osal::AddressFamily::IPv4,
                                                        vinc::osal::SocketType::Stream));
        take(reservation.bind(vinc::osal::IpEndpoint{vinc::osal::IPv4Address::loopback(), 0}));
        const auto new_port = std::get<vinc::osal::IpEndpoint>(take(reservation.local_address())).port;
        take(vinc::detail::ManagerAccess::param_command(*manager, {"set", "ui.port", std::to_string(new_port)}));
        check(bool(client.Get("/api/ui")), "port edit does not stop old listener");
        check(!vinc::detail::ManagerAccess::param_command(*manager, {"set", "ui.port", "65536"}),
              "UI invalid port rejected without mutation");
        const auto old_headers = authorize(client);
        const auto forbidden = manager->stop_module(mid, Clock::now() + operation_budget);
        check(!forbidden && forbidden.error().is(vinc::module_system::ErrorCode::SystemModuleProtected),
              "ordinary stop cannot terminate UI");
        take(vinc::detail::ManagerAccess::set_system_enabled(*manager, "ui", false,
            Clock::now() + operation_budget));
        auto disabled = manager->inspect(mid);
        check(disabled && disabled->state == vinc::ModuleState::Running && disabled->system_enabled == false,
              "disable stops HTTP, not its Module process");
        check(!client.Get("/api/ui"), "disabled HTTP listener is closed");
        std::stop_source cancelled;
        cancelled.request_stop();
        const auto cancelled_enable = vinc::detail::ManagerAccess::set_system_enabled(*manager, "ui", true,
            Clock::now() + operation_budget, cancelled.get_token());
        check(!cancelled_enable && cancelled_enable.error().is(vinc::module_system::ErrorCode::Cancelled),
              "cancelled toggle is not sent");
        const auto expired_enable = vinc::detail::ManagerAccess::set_system_enabled(*manager, "ui", true, Clock::now());
        check(!expired_enable && expired_enable.error().is(vinc::module_system::ErrorCode::Timeout),
              "expired toggle is not sent");
        check(manager->inspect(mid)->system_enabled == false, "rejected toggles preserve disabled intent");
        output.take();
        take(reservation.close());
        take(vinc::detail::ManagerAccess::set_system_enabled(*manager, "ui", true,
            Clock::now() + operation_budget));
        trace.clear();
        const auto enable_deadline = Clock::now() + operation_budget;
        while (trace.find(prefix) == std::string::npos) {
            for (const auto& event : output.take().events) {
                trace += event->bytes;
            }
            check(Clock::now() < enable_deadline, "re-enabled UI URL observed");
            std::this_thread::sleep_for(observe_interval);
        }
        const auto enabled_port = std::stoi(trace.substr(trace.find(prefix) + prefix.size()));
        check(enabled_port == new_port, "explicit re-enable reads newly committed port");
        httplib::Client enabled_client("127.0.0.1", enabled_port);
        enabled_client.set_read_timeout(operation_budget);
        const auto expired = enabled_client.Get("/api/topics", old_headers);
        check(expired && expired->status == 401, "re-enable invalidates old browser capability");
        check(manager->inspect(mid)->state == vinc::ModuleState::Running, "enable preserves MID");
        manager->begin_shutdown();
        take(manager->wait_shutdown(std::chrono::steady_clock::now() + operation_budget));
        check(manager->inspect(mid)->state == vinc::ModuleState::Stopped, "shutdown stops System UI");

        auto invalid_manager = take(vinc::test::create_manager());
        take(invalid_manager->register_module_type(type));
        const auto failed = take(invalid_manager->start_module("webUi", {"--root", root, "--port", "invalid"}));
        check(!invalid_manager->wait_started(failed), "bad option is a Module startup error");
        invalid_manager->begin_shutdown();
        take(invalid_manager->wait_shutdown(Clock::now() + operation_budget));

        auto occupied = take(vinc::osal::Socket::open(vinc::osal::AddressFamily::IPv4,
                                                     vinc::osal::SocketType::Stream));
        take(occupied.bind(vinc::osal::IpEndpoint{vinc::osal::IPv4Address::loopback(), 0}));
        take(occupied.listen(1));
        const auto occupied_port = std::get<vinc::osal::IpEndpoint>(take(occupied.local_address())).port;
        auto conflict_manager = take(vinc::test::create_manager());
        take(conflict_manager->register_module_type(type));
        const auto conflict = take(conflict_manager->start_module("webUi",
            {"--root", root, "--port", std::to_string(occupied_port)}));
        check(!conflict_manager->wait_started(conflict), "occupied UI port fails startup");
        const auto retained = take(vinc::detail::ManagerAccess::read_params(*conflict_manager, {"ui.port"}));
        check(take(retained.at("ui.port").get<std::uint16_t>()) == occupied_port,
              "bind failure preserves requested configuration");
        conflict_manager->begin_shutdown();
        take(conflict_manager->wait_shutdown(Clock::now() + operation_budget));
        std::cout << "UI module tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
