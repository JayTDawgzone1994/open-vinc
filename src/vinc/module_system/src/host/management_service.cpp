#include <vinc/module/detail/management_service.hpp>
#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/param/detail/manager.hpp>
#include <vinc/config.hpp>
#include <algorithm>
#include <chrono>

namespace vinc::detail {
using namespace management;
using namespace std::chrono_literals;
namespace {
using Clock = control::Clock;
constexpr std::size_t retained_limit = 256;
constexpr std::size_t operation_id_limit = 128;
constexpr auto retention = 5min;
constexpr auto stop_wait = 10s;
constexpr auto input_wait = 5s;

void respond(control::Session& session, std::uint64_t request, Object object) {
    auto bytes = encode_command_object(object, management_body_limit, management_depth, management_nodes);
    if (!bytes) {
        bytes = encode_command_object(management_error(-32011, "capacity_exceeded"));
    }
    if (bytes) {
        control::Frame frame{control::Kind::Response, management_domain, management_version, request};
        frame.payload = std::move(*bytes);
        // Losing a response never rolls back an operation or retargets another Session.
        (void)session.send(std::move(frame));
    }
}

bool unknown(const Error& error) {
    using Code = module_system::ErrorCode;
    return error.is(Code::TimeoutOutcomeUnknown) || error.is(Code::CancelledOutcomeUnknown) ||
        error.is(Code::GenerationChangedOutcomeUnknown) || error.is(Code::SessionEndedOutcomeUnknown) ||
        error.is(Code::ReplyOutcomeUnknown) || error.is(param::ErrorCode::TimeoutOutcomeUnknown) ||
        error.is(param::ErrorCode::CancelledOutcomeUnknown);
}

Object failed(const Error& error, bool uncertain = false) {
    auto failure = management_failure(error);
    return {{"state", (uncertain || unknown(error)) ? "outcome_unknown" : "failed"},
            {"error", std::move(failure.at("error"))}};
}

bool read_args(const Object& p, std::vector<std::string>& args) {
    auto array = field<Array>(p, "args");
    if (!array) {
        return false;
    }
    for (const auto& value : *array) {
        auto arg = std::get_if<std::string>(&value.value);
        if (!arg || arg->find('\0') != std::string::npos) {
            return false;
        }
        args.push_back(*arg);
    }
    return true;
}
}

ManagementService::ManagementService(ModuleManager& manager, message_bus::detail::BusManager& bus,
        param::detail::ParamManager& params, std::string name, std::string id, bool startup, Deadline created)
    : manager_(manager), bus_(bus), params_(params), name_(std::move(name)), id_(std::move(id)), created_(created) {
    script(startup ? "pending" : "none", {});
    dispatcher_ = std::jthread([this](std::stop_token token) { dispatch(token); });
    // Preserve Param submission order. A slow command must not occupy the stop lane.
    workers_.emplace_back([this](std::stop_token token) { work(token, stops_); });
    workers_.emplace_back([this](std::stop_token token) { work(token, writes_); });
    for (int worker = 0; worker < 2; ++worker) {
        workers_.emplace_back([this](std::stop_token token) { work(token, actions_); });
    }
}

ManagementService::~ManagementService() {
    shutdown();
}

void ManagementService::shutdown() {
    dispatcher_.request_stop();
    for (auto& worker : workers_) {
        worker.request_stop();
    }
}

void ManagementService::script(std::string state, std::optional<Error> error) {
    std::lock_guard lock(mutex_);
    script_ = {{"state", std::move(state)}, {"error", nullptr}};
    if (error) {
        script_["error"] = management_diagnostic(*error);
    }
}

void ManagementService::submit(const std::shared_ptr<control::Session>& session, control::Frame frame) {
    {
        std::lock_guard lock(mutex_);
        if (requests_.size() < management_inflight && !dispatcher_.get_stop_token().stop_requested()) {
            requests_.push_back({session, std::move(frame), Clock::now() + input_wait});
            wake_.notify_all();
            return;
        }
    }
    respond(*session, frame.request, busy());
}

void ManagementService::dispatch(std::stop_token token) {
    while (!token.stop_requested()) {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, token, [&] { return !requests_.empty(); });
        if (token.stop_requested()) {
            return;
        }
        auto input = std::move(requests_.front());
        requests_.pop_front();
        lock.unlock();
        if (input.session->state() != control::State::Open) {
            continue;
        }

        try {
            auto object = decode_command_object(input.frame.payload, management_body_limit,
                                                management_depth, management_nodes);
            Object result = invalid();
            if (Clock::now() >= input.deadline) {
                result = management_error(-32008, "timeout");
            } else if (object && object->size() == 2 && field<std::string>(*object, "method") &&
                       field<Object>(*object, "params")) {
                result = handle(text(*object, "method"), std::get<Object>(std::move(object->at("params").value)));
            }
            respond(*input.session, input.frame.request, std::move(result));
        } catch (const std::bad_alloc&) {
            respond(*input.session, input.frame.request, management_error(-32011, "capacity_exceeded"));
        }
    }
}

Object ManagementService::handle(std::string method, Object params) {
    if (method == "module.start" || method == "module.stop" || method == "module.command" ||
        method == "param.set" || method == "param.save" || method == "app.shutdown" ||
        method == "operation.get") {
        if (!field<std::string>(params, "appInstanceId")) {
            return invalid();
        }
        if (text(params, "appInstanceId") != id_) {
            return management_error(-32002, "app_instance_changed");
        }
        return admit(method, std::move(params));
    }
    return query(method, std::move(params));
}

Object ManagementService::admit(const std::string& method, Object p) {
    const auto key = text(p, "operationId");
    if (key.empty() || key.size() > operation_id_limit) {
        return invalid();
    }
    p.erase("appInstanceId");
    p.erase("operationId");
    auto op = std::make_shared<Operation>();
    op->method = method;
    if (method == "module.start") {
        if (!keys(p, {"type","args"}) || text(p, "type").empty()) {
            return invalid();
        }
        p.try_emplace("args", Array{});
        op->args.push_back(text(p, "type"));
        if (!read_args(p, op->args) || !control::encode_arguments(op->args)) {
            return invalid();
        }
    } else if (method == "module.stop" || method == "module.command") {
        auto mid = decimal(text(p, "mid"));
        if (!mid || !valid_mid(*mid) || !keys(p, {"mid", "args"})) {
            return invalid();
        }
        op->mid = *mid;
        if (method == "module.command" ? !read_args(p, op->args) : p.contains("args")) {
            return invalid();
        }
    } else if (method == "param.set") {
        if (!keys(p, {"name", "type", "value"}) || text(p, "name").empty()) {
            return invalid();
        }
        op->value = parameter_value(p);
        if (!op->value) {
            return invalid();
        }
        // Identity follows the declared numeric type, including the sign of floating zero.
        p["value"] = param::value_text(*op->value);
    } else if (!p.empty()) {
        return invalid();
    }

    {
        std::lock_guard lock(mutex_);
        const auto now = Clock::now();
        std::erase_if(journal_, [now](const auto& item) { return item.second->expires <= now; });
        auto found = journal_.find(key);
        if (found != journal_.end()) {
            auto& existing = *found->second;
            if (method != "operation.get" && (existing.method != method || existing.params != p)) {
                return management_error(-32006, "operation_conflict");
            }
            return success(existing.result);
        }
        if (method == "operation.get") {
            return management_error(-32007, "operation_unknown");
        }
        if (requested_) {
            return management_error(-32012, "app_closing");
        }
    }

    // Only this dispatcher admits operations. Release its mutex before taking any Manager lock.
    if (method == "module.start") {
        auto types = ManagerAccess::control_types(manager_);
        auto type = std::ranges::find(types, text(p, "type"), &ManagerAccess::TypeInfo::name);
        if (type == types.end()) {
            return management_error(-32003, "module_type_not_found");
        }
        if (type->system) {
            return management_error(-32005, "system_module_protected");
        }
    } else if (op->mid) {
        auto record = method == "module.stop"
            ? ManagerAccess::pin_stop(manager_, op->mid, op->stop_pin)
            : manager_.inspect(op->mid);
        if (!record) {
            return management_error(-32004, "module_not_found");
        }
        if (record->kind == ModuleKind::System) {
            auto error = management_error(-32005, "system_module_protected");
            auto& details = std::get<Object>(error.at("error").value);
            std::get<Object>(details.at("data").value)["mid"] = std::to_string(op->mid);
            return error;
        }
        if (method == "module.command") {
            if (record->state != ModuleState::Running) {
                return management_error(-32015, "not_ready");
            }
            op->args.insert(op->args.begin(), record->name);
            if (!control::encode_arguments(op->args)) {
                return invalid();
            }
        }
        op->result["mid"] = std::to_string(op->mid);
    }

    op->params = std::move(p);
    op->result["operationId"] = key;
    op->result["method"] = method;
    op->result["state"] = "accepted";
    std::lock_guard lock(mutex_);
    if (journal_.size() >= retained_limit) {
        return management_error(-32011, "capacity_exceeded");
    }
    if (std::ranges::count_if(journal_, [](const auto& pair) {
            return pair.second->expires == Deadline::max();
        }) >= static_cast<std::ptrdiff_t>(management_inflight)) {
        return busy();
    }
    journal_.emplace(key, op);
    if (method == "app.shutdown") {
        requested_ = true;
    } else {
        try {
            if (method == "module.stop") {
                stops_.push_back(op);
            } else if (method.starts_with("param.")) {
                writes_.push_back(op);
            } else {
                actions_.push_back(op);
            }
        } catch (...) {
            journal_.erase(key);
            throw;
        }
        wake_.notify_all();
    }
    return success(op->result);
}

void ManagementService::work(std::stop_token token, Queue& queue) {
    while (!token.stop_requested()) {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, token, [&] { return !queue.empty(); });
        if (token.stop_requested()) {
            return;
        }
        auto op = std::move(queue.front());
        queue.pop_front();
        op->result["state"] = "running";
        lock.unlock();

        Object result;
        try {
            result = execute(*op, token);
        } catch (const std::bad_alloc&) {
            result = failed(Error{module_system::ErrorCode::ResourceExhausted,
                                  module_system::ErrorOperation::Command}, true);
        }
        lock.lock();
        for (auto& [key, value] : result) {
            op->result[key] = std::move(value);
        }
        op->expires = Clock::now() + retention;
    }
}

Object ManagementService::execute(Operation& op, std::stop_token token) {
    Object result{{"state", "succeeded"}, {"error", nullptr}};
    if (op.method == "module.start") {
        std::shared_ptr<ManagerAccess::StartTicket> ticket;
        auto mid = ManagerAccess::start(manager_, text(op.params, "type"), std::move(op.args),
                                        {}, false, &ticket);
        if (!mid) {
            return failed(mid.error());
        }
        {
            std::lock_guard lock(mutex_);
            op.result["mid"] = std::to_string(*mid);
        }
        auto ready = ManagerAccess::wait_for_start(ticket, token);
        if (!ready) {
            return failed(ready.error(), ready.error().is(module_system::ErrorCode::Timeout) ||
                                        token.stop_requested());
        }
        result["ready"] = true;
    } else if (op.method == "module.stop") {
        ManagerAccess::ControlSnapshot record;
        auto stopped = ManagerAccess::stop(manager_, op.mid, Clock::now() + stop_wait, &record,
                                           std::move(op.stop_pin));
        if (!stopped) {
            return failed(stopped.error(), stopped.error().is(module_system::ErrorCode::Timeout));
        }
        result.merge(stop_evidence(record, record.termination_requested));
    } else if (op.method == "module.command") {
        auto reply = manager_.command(op.mid, std::move(op.args), Clock::now() + config::shell_command_timeout, token);
        if (!reply) {
            result = failed(reply.error());
            result["returnCode"] = nullptr;
            result["data"] = nullptr;
            return result;
        }
        if (reply->return_code != 0) {
            result["state"] = "failed";
        }
        result["returnCode"] = reply->return_code;
        result["data"] = nullptr;
        if (reply->data) {
            result["data"] = std::move(*reply->data);
        }
    } else {
        auto failure = [](const Error& error) {
            auto detail = parameter_failure(error);
            return Object{{"state", unknown(error) ? "outcome_unknown" : "failed"},
                          {"error", std::move(detail.at("error"))}};
        };
        if (op.method == "param.set") {
            auto name = text(op.params, "name");
            std::optional<Error> apply_error;
            auto updated = ManagerAccess::control_set(manager_, name, std::move(*op.value), apply_error);
            if (!updated) {
                return failure(updated.error());
            }
            result.merge(parameter_entry(name, *updated));
            if (apply_error) {
                result["applyError"] = management_diagnostic(*apply_error);
            }
        } else {
            auto saved = params_.save_current();
            if (!saved) {
                return failure(saved.error());
            }
        }
    }
    return result;
}
}
