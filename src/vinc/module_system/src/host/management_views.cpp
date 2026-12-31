#include <vinc/module/detail/management_service.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <vinc/param/detail/manager.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>

namespace vinc::detail::management {
std::optional<std::uint64_t> decimal(std::string_view s) {
    std::uint64_t number = 0;
    if (s.empty() || (s.size() > 1 && s.front() == '0')) {
        return {};
    }
    auto [last, ec] = std::from_chars(s.data(), s.data() + s.size(), number);
    if (ec != std::errc{} || last != s.data() + s.size()) {
        return {};
    }
    return number;
}

bool keys(const Object& p, std::initializer_list<std::string_view> names) {
    return std::ranges::all_of(p, [&](const auto& entry) {
        return std::ranges::find(names, entry.first) != names.end();
    });
}

std::optional<param::Value> parameter_value(const Object& p) {
    auto type = param::parse_type(text(p, "type"));
    if (!type || !p.contains("value")) {
        return {};
    }
    using Type = param::Type;
    auto parse = [&](std::string_view repr) -> std::optional<param::Value> {
        auto converted = param::parse_value(*type, repr);
        if (!converted) {
            return {};
        }
        return *converted;
    };
    const bool real = *type == Type::Float || *type == Type::Double;
    if (auto flag = field<bool>(p, "value"); flag && *type == Type::Bool) {
        return *flag;
    }
    if (auto token = field<std::string>(p, "value")) {
        if (*type == Type::String || *type == Type::Int64 || *type == Type::UInt64 ||
            (real && (*token == "nan" || *token == "inf" || *token == "-inf"))) {
            return parse(*token);
        }
        return {};
    }
    if (real) {
        if (auto number = field<double>(p, "value")) {
            return parse(param::value_text(*number));
        }
    }
    if (real || (*type >= Type::Int8 && *type <= Type::UInt32)) {
        if (auto number = field<std::int64_t>(p, "value")) {
            return parse(std::to_string(*number));
        }
        if (auto number = field<std::uint64_t>(p, "value")) {
            return parse(std::to_string(*number));
        }
    }
    return {};
}

Value external(const param::Value& value) {
    return std::visit([](const auto& item) -> Value {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_floating_point_v<T>) {
            if (std::isnan(item)) {
                return "nan";
            }
            if (!std::isfinite(item)) {
                return item < 0 ? "-inf" : "inf";
            }
            return item;
        } else if constexpr (std::is_integral_v<T> && sizeof(T) == 8) {
            return std::to_string(item);
        } else {
            return item;
        }
    }, value);
}

Object parameter_entry(std::string_view name, const param::Entry& entry) {
    std::string_view hint = "none";
    if (entry.restart_hint == param::RestartHint::Module) {
        hint = "module";
    } else if (entry.restart_hint == param::RestartHint::App) {
        hint = "app";
    }
    return {{"name", name}, {"type", param::type_name(param::type_of(entry.value))},
            {"value", external(entry.value)}, {"default", external(entry.default_value)},
            {"permission", entry.permission == param::Permission::Public ? "public" : "limited"},
            {"restartHint", hint}, {"version", std::to_string(entry.version)},
            {"timestampNs", std::to_string(entry.timestamp)}};
}

Object parameter_failure(const Error& e) {
    using Code = param::ErrorCode;
    if (e.is(Code::TypeMismatch)) {
        return management_error(-32014, "type_mismatch", &e);
    }
    if (e.is(Code::NotFound)) {
        return management_error(-32013, "param_not_found", &e);
    }
    if (e.is(Code::InvalidName) || e.is(Code::InvalidValue)) {
        return management_error(-32602, "invalid_params", &e);
    }
    if (e.is(Code::Busy)) {
        return busy();
    }
    if (e.is(Code::Timeout)) {
        return management_error(-32008, "timeout", &e);
    }
    return management_failure(e);
}

Object exit_info(const osal::ExitStatus& exit) {
    return {{"kind", exit.kind == osal::ExitKind::Code ? "code" : "signal"},
            {"value", exit.value}, {"coreDumped", exit.core_dumped}};
}
}

namespace vinc::detail {
using namespace management;
using namespace std::chrono_literals;
namespace {
constexpr std::string_view states[]{"queued", "starting", "running", "stopping",
                                    "restart_waiting", "stopped", "failed"};
constexpr std::size_t parameter_page = 12;
constexpr std::size_t module_page = 4;
constexpr std::size_t catalog_page = 16;
constexpr auto cursor_lifetime = 2min;
constexpr std::size_t cursor_limit = 512;
// One Control request may skip empty Bus pages, never merge or split rows.
// Each additional read yields the registry worker to other queued work.
constexpr std::size_t topic_scan_turns = 4;
constexpr auto topic_continue_window = 2ms;
constexpr auto topic_read_timeout = 2s;

std::string_view state_name(const ModuleSnapshot& snapshot) {
    return states[static_cast<unsigned>(snapshot.state)];
}

Value diagnostic(const std::optional<ModuleDiagnostic>& failure) {
    if (!failure) {
        return nullptr;
    }
    auto value = management_diagnostic(failure->error);
    value["mid"] = std::to_string(failure->mid);
    return value;
}

}

Object management::stop_evidence(const ModuleSnapshot& m, bool termination_requested) {
    Object row{{"failure", nullptr}, {"cleanupFailure", nullptr}, {"exit", nullptr},
               {"terminationRequested", termination_requested}};
    if (m.last_failure && m.last_failure->mid == m.mid) {
        row["failure"] = diagnostic(m.last_failure);
    }
    if (m.cleanup_failure && m.cleanup_failure->mid == m.mid) {
        row["cleanupFailure"] = diagnostic(m.cleanup_failure);
    }
    if (m.last_exit) {
        auto exit = exit_info(*m.last_exit);
        exit["mid"] = std::to_string(m.mid);
        row["exit"] = std::move(exit);
    }
    return row;
}

namespace {
Object module_info(const ManagerAccess::ControlSnapshot& m) {
    const bool user = m.kind == ModuleKind::User;
    const bool active = m.state != ModuleState::Stopped && m.state != ModuleState::Failed;
    Object row{{"mid", std::to_string(m.mid)}, {"pid", std::to_string(m.pid)},
               {"name", m.name}, {"type", m.module_type}, {"kind", user ? "user" : "system"},
               {"state", state_name(m)}, {"ready", m.state == ModuleState::Running},
               {"health", health_name(m.health.level)},
               {"stoppable", user && active}, {"restarts", m.restarts},
               {"restartRateLimited", m.restart_rate_limited},
               {"lastFailure", diagnostic(m.last_failure)}};
    row.merge(stop_evidence(m, m.termination_requested));
    return row;
}

Object module_health(const ModuleSnapshot& m) {
    const bool running = m.state == ModuleState::Running;
    Object result{{"mid", std::to_string(m.mid)}, {"state", state_name(m)}, {"ready", running},
                  {"health", health_name(m.health.level)}, {"reason", nullptr}, {"changedAgoMs", nullptr},
                  {"current", running && m.health.revision != 0}};
    if (!m.health.reason().empty()) {
        result["reason"] = m.health.reason();
    }
    if (auto age = m.health.changed_ago_ms()) {
        result["changedAgoMs"] = std::to_string(*age);
    }

    return success(std::move(result));
}

Object discovery(std::string_view name, std::string_view id) {
    Array methods{"control.discover", "app.info", "app.shutdown", "module.types", "module.list",
                  "module.health", "module.describe", "module.start", "module.stop", "module.command", "topic.list",
                  "topic.describe", "topic.stats", "param.list", "param.get", "param.set", "param.save",
                  "param.status", "operation.get"};
    return success({{"name", name}, {"appInstanceId", id}, {"apiVersion", "1.1"},
                    {"pid", std::to_string(osal::current_process_id())}, {"methods", std::move(methods)},
                    {"features", Object{{"authentication", false}, {"events", false}, {"batch", false},
                                        {"topicPrefix", true}}}});
}

bool filters(const Object& params) {
    return std::ranges::all_of(params, [](const auto& entry) {
        if (entry.first == "includeSystem") {
            return std::holds_alternative<bool>(entry.second.value);
        }
        return std::holds_alternative<std::string>(entry.second.value);
    });
}

Object invalid_cursor() {
    return management_error(-32016, "invalid_cursor");
}
}

Value ManagementService::next(std::string method, const Object& p, std::string after, MID module_ceiling) {
    if (after.empty()) {
        return nullptr;
    }
    const auto now = control::Clock::now();
    std::erase_if(cursors_, [now](const auto& item) { return item.second.expires <= now; });
    if (cursors_.size() >= cursor_limit) {
        auto oldest = std::ranges::min_element(cursors_, {}, [](const auto& item) { return item.second.expires; });
        cursors_.erase(oldest);
    }
    auto cursor = id_ + "-" + std::to_string(++sequence_);
    cursors_.emplace(cursor, Cursor{std::move(method), p, std::move(after), now + cursor_lifetime,
                                    module_ceiling});
    return cursor;
}

Object ManagementService::query(const std::string& method, Object p) {
    if (method == "control.discover") {
        return p.empty() ? discovery(name_, id_) : invalid();
    }
    if (method == "app.info") {
        if (!p.empty()) {
            return invalid();
        }
        const auto modules = ManagerAccess::counts(manager_);
        const auto uptime = std::chrono::duration_cast<std::chrono::milliseconds>(control::Clock::now() - created_);
        std::lock_guard lock(mutex_);
        return success({{"name", name_}, {"appInstanceId", id_}, {"frameworkVersion", VINC_FRAMEWORK_VERSION},
                        {"pid", std::to_string(osal::current_process_id())}, {"uptimeMs", std::to_string(uptime.count())},
                        {"state", requested_ ? "closing" : "running"}, {"startupScript", script_},
                        {"modules", Object{{"total", modules.total}, {"running", modules.running}}}});
    }
    if (method == "param.status") {
        if (!p.empty()) {
            return invalid();
        }
        auto status = params_.status();
        if (!status) {
            return parameter_failure(status.error());
        }
        Object result{{"persistenceEnabled", status->enabled}, {"notice", status->notice}, {"lastError", nullptr}};
        if (status->last_error) {
            result["lastError"] = management_diagnostic(*status->last_error);
        }
        return success(std::move(result));
    }

    if (!filters(p)) {
        return invalid();
    }
    if (method == "param.get") {
        const auto name = text(p, "name");
        if (!keys(p, {"name"}) || name.empty()) {
            return invalid();
        }
        auto entries = params_.read_current({name});
        if (!entries) {
            return parameter_failure(entries.error());
        }
        return success(parameter_entry(name, entries->at(name)));
    }

    if (method == "module.health") {
        const auto mid = decimal(text(p, "mid"));
        if (!mid || !valid_mid(*mid) || !keys(p, {"mid"})) {
            return invalid();
        }

        // One snapshot keeps the lifecycle and report on the same MID, even during restart.
        auto snapshot = manager_.inspect(*mid);
        if (!snapshot) {
            return management_error(-32004, "module_not_found");
        }

        return module_health(*snapshot);
    }

    std::string after;
    MID module_ceiling = invalid_mid;
    if (p.contains("cursor")) {
        auto cursor = cursors_.find(text(p, "cursor"));
        p.erase("cursor");
        if (cursor == cursors_.end() || cursor->second.method != method || cursor->second.filters != p ||
            cursor->second.expires <= control::Clock::now()) {
            return invalid_cursor();
        }
        after = cursor->second.after;
        module_ceiling = cursor->second.module_ceiling;
    }
    if (method.starts_with("topic.")) {
        return topics(method, p, after);
    }
    Array rows;
    std::string last;
    if (method == "param.list") {
        if (!keys(p, {"search"})) {
            return invalid();
        }
        auto snapshot = params_.inspect();
        if (!snapshot) {
            return parameter_failure(snapshot.error());
        }
        const auto search = text(p, "search");
        auto it = snapshot->entries.upper_bound(after);
        for (; it != snapshot->entries.end(); ++it) {
            if (it->first.contains(search)) {
                rows.emplace_back(parameter_entry(it->first, it->second));
            }
            if (rows.size() == parameter_page && std::next(it) != snapshot->entries.end()) {
                last = it->first;
                break;
            }
        }
        return success({{"params", std::move(rows)}, {"next", next(method, p, last)}});
    }
    const bool system = p.contains("includeSystem") && *field<bool>(p, "includeSystem");
    if (method == "module.types") {
        if (!keys(p, {"includeSystem"})) {
            return invalid();
        }
        for (const auto& type : ManagerAccess::control_types(manager_)) {
            if (type.name <= after || (!system && type.system)) {
                continue;
            }
            rows.emplace_back(Object{{"name", type.name}, {"language", type.python ? "python" : "cpp"},
                                     {"kind", type.system ? "system" : "user"}, {"startable", !type.system}});
            if (rows.size() == catalog_page) {
                last = type.name;
                break;
            }
        }
        return success({{"types", std::move(rows)}, {"next", next(method, p, last)}});
    }

    auto mid = decimal(text(p, "mid"));
    if (p.contains("mid") && (!mid || !valid_mid(*mid))) {
        return invalid();
    }
    const auto position = decimal(after).value_or(0);
    if (method == "module.list") {
        const auto state = text(p, "state");
        if (!keys(p, {"mid","name","type","state","includeSystem"}) ||
            (p.contains("state") && std::ranges::find(states, state) == std::end(states))) {
            return invalid();
        }
        // Pin only the highest MID on the first page. States stay live, but
        // new admissions and retries cannot extend this cursor chain.
        if (module_ceiling == invalid_mid) {
            module_ceiling = ManagerAccess::last_mid(manager_);
        }
        auto cursor = mid ? (std::max)(position, *mid - 1) : position;
        while (cursor < module_ceiling && rows.size() < module_page) {
            auto modules = ManagerAccess::control_page(manager_, cursor, module_page);
            for (const auto& m : modules) {
                cursor = m.mid;
                if (cursor > module_ceiling) {
                    break;
                }
                if ((!system && m.kind == ModuleKind::System) || (mid && m.mid != *mid) ||
                    (p.contains("name") && m.name != text(p, "name")) ||
                    (p.contains("type") && m.module_type != text(p, "type")) ||
                    (p.contains("state") && state_name(m) != state)) {
                    continue;
                }
                rows.emplace_back(module_info(m));
                if (rows.size() == module_page) {
                    if (m.mid < module_ceiling) {
                        last = std::to_string(m.mid);
                    }
                    break;
                }
            }
            if (modules.size() < module_page || (mid && *mid <= cursor)) {
                break;
            }
        }
        return success({{"modules", std::move(rows)}, {"next", next(method, p, last, module_ceiling)}});
    }
    if (method == "module.describe") {
        if (!keys(p, {"mid"}) || !mid) {
            return invalid();
        }
        auto m = manager_.inspect(*mid);
        if (!m) {
            return management_error(-32004, "module_not_found");
        }
        const bool accepts = m->kind == ModuleKind::User && m->state == ModuleState::Running;
        CommandCatalog catalog;
        if (accepts) {
            auto registered = manager_.describe_commands(*mid);
            if (!registered) {
                return management_failure(registered.error());
            }
            catalog = std::move(*registered);
        }
        for (auto i = position; i < catalog.commands.size(); ++i) {
            rows.emplace_back(std::move(catalog.commands[i]));
            if (rows.size() == catalog_page && i + 1 < catalog.commands.size()) {
                last = std::to_string(i + 1);
                break;
            }
        }
        return success({{"mid", std::to_string(*mid)}, {"acceptsCommandArgs", accepts},
                        {"commandDescriptionsComplete", catalog.complete}, {"commands", std::move(rows)},
                        {"next", next(method, p, last)}});
    }
    return management_error(-32601, "method_not_found");
}

namespace {
std::string_view topic_kind(std::string_view name) {
    if (name.starts_with("!/")) {
        return "dedicated";
    }
    if (name.starts_with('@')) {
        return "remote";
    }
    return "local";
}

Object bus_error(const Error& e) {
    using Code = message_bus::ErrorCode;
    if (e.is(Code::InvalidArgument)) {
        return invalid();
    }
    if (e.is(Code::Protocol)) {
        return invalid_cursor();
    }
    if (e.is(Code::Timeout)) {
        return management_error(-32008, "timeout", &e);
    }
    if (e.is(Code::CapacityExceeded) || e.is(Code::ResourceExhausted)) {
        return management_error(-32011, "capacity_exceeded", &e);
    }
    return management_failure(e);
}

Result<message_bus::TopicPage> read_topic_page(message_bus::detail::BusManager& bus,
        message_bus::TopicQuery query, message_bus::detail::TopicMatch match, Deadline deadline) {
    // The dispatcher also admits other management requests. Stop starting
    // extra reads under load; an admitted read still has the original deadline.
    const auto continue_until = control::Clock::now() + topic_continue_window;
    for (std::size_t turn = 1; ; ++turn) {
        auto page = bus.query_topics(query, deadline, match);
        if (!page || !page->topics.empty() || page->next.empty() || turn >= topic_scan_turns ||
            control::Clock::now() >= continue_until) {
            return page;
        }

        query.cursor = std::move(page->next);
    }
}
}

Object ManagementService::topics(const std::string& method, const Object& p, std::string after) {
    const auto deadline = control::Clock::now() + topic_read_timeout;
    if (method == "topic.list") {
        using message_bus::detail::TopicMatch;
        const auto schema = decimal(text(p, "schema"));
        const bool by_prefix = p.contains("prefix");
        if (!keys(p, {"search", "prefix", "schema"}) || (p.contains("schema") && !schema) ||
            (by_prefix && p.contains("search"))) {
            return invalid();
        }

        const auto match = by_prefix ? TopicMatch::Prefix : TopicMatch::Contains;
        message_bus::TopicQuery query{text(p, by_prefix ? "prefix" : "search"), schema.value_or(0), std::move(after)};
        auto page = read_topic_page(bus_, std::move(query), match, deadline);
        if (!page) {
            return bus_error(page.error());
        }
        Array rows;
        for (const auto& t : page->topics) {
            rows.emplace_back(Object{{"name", t.name}, {"schema", std::to_string(t.schema)},
                                     {"publisherCount", t.publishers}, {"kind", topic_kind(t.name)}});
        }
        return success({{"topics", std::move(rows)}, {"next", next(method, p, page->next)}});
    }
    if (method != "topic.describe" && method != "topic.stats") {
        return management_error(-32601, "method_not_found");
    }
    const auto name = text(p, "topic");
    if (!keys(p, {"topic"}) || name.empty()) {
        return invalid();
    }
    Array publishers;
    if (method == "topic.describe") {
        auto result = bus_.describe_topic(name, after, deadline);
        if (!result) {
            return bus_error(result.error());
        }
        if (!*result) {
            return management_error(-32010, "topic_not_found");
        }
        const auto& page = **result;
        for (const auto& row : page.publishers) {
            const auto& pub = row.publisher;
            const auto& s = pub.stats;
            publishers.emplace_back(Object{{"publisherId", std::to_string(pub.id)},
                {"mid", std::to_string(pub.owner)}, {"name", pub.name},
                {"allocation", row.allocation == message_bus::Allocation::Lazy ? "lazy" : "eager"},
                {"ringActive", pub.ring_epoch != 0}, {"ringEpoch", std::to_string(pub.ring_epoch)},
                {"requestedSlots", s.requested_slots}, {"effectiveSlots", s.effective_slots},
                {"maxMessageBytes", std::to_string(s.max_message_bytes)}, {"sharedBytes", std::to_string(s.shared_bytes)}});
        }
        Array readers;
        for (const auto& sub : page.subscribers) {
            readers.emplace_back(Object{{"mid", std::to_string(sub.mid)}, {"name", sub.module_name},
                                        {"subscriptionId", std::to_string(sub.subscription_id)}});
        }
        return success({{"topic", name}, {"kind", topic_kind(name)}, {"schema", std::to_string(page.schema)},
                        {"publishers", std::move(publishers)}, {"subscribers", std::move(readers)},
                        {"next", next(method, p, page.next)}});
    }

    auto result = bus_.inspect_topic(name, deadline);
    if (!result) {
        return bus_error(result.error());
    }
    if (!*result) {
        return management_error(-32010, "topic_not_found");
    }
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        control::Clock::now().time_since_epoch()).count();
    const auto& topic = **result;
    for (const auto& pub : topic.publishers) {
        const auto& stats = pub.stats;
        publishers.emplace_back(Object{{"publisherId", std::to_string(pub.id)},
            {"ringEpoch", std::to_string(pub.ring_epoch)}, {"published", std::to_string(stats.published)},
            {"collisions", std::to_string(stats.collisions)}, {"readerTimeouts", std::to_string(stats.reader_timeouts)},
            {"totalWaitNs", std::to_string(stats.total_wait_ns)}, {"longestWaitNs", std::to_string(stats.longest_wait_ns)},
            {"currentWaitNs", std::to_string(stats.current_wait_ns)}});
    }
    Object totals{{"lostMessages", std::to_string(topic.lost_messages)},
                  {"oversizedMessages", std::to_string(topic.oversized_messages)},
                  {"overwriteEvents", std::to_string(topic.overwrite_events)}};
    return success({{"topic", name}, {"sampledAtNs", std::to_string(now)}, {"publishers", std::move(publishers)},
                    {"readerTotals", std::move(totals)}});
}
}
