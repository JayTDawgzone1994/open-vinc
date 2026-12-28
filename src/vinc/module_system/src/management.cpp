#include <vinc/module/detail/management.hpp>
#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/error.hpp>

namespace vinc::detail {
using Code = module_system::ErrorCode;
using Op = module_system::ErrorOperation;
namespace {
CommandObject diagnostic_record(const ErrorRecord& error) {
    CommandObject result{{"domain", static_cast<std::uint32_t>(error.domain)},
                         {"code", error.code}, {"operation", error.operation}};
    if (error.native) {
        result["native"] = CommandObject{{"source", static_cast<std::uint32_t>(error.native.source)},
                                         {"value", std::to_string(error.native.value())}};
    }
    return result;
}
}

CommandObject management_diagnostic(const Error& error) {
    auto result = diagnostic_record(error.record());
    CommandArray causes;
    for (const auto& cause : error.causes()) {
        causes.emplace_back(diagnostic_record(cause));
    }
    result["causes"] = std::move(causes);
    result["truncated"] = error.truncated();
    return result;
}

CommandObject management_error(int code, std::string_view reason, const Error* cause) {
    CommandObject data{{"reason", reason}, {"retryable", code == -32009}};
    if (cause) {
        data["cause"] = management_diagnostic(*cause);
    }
    return {{"error", CommandObject{{"code", code}, {"message", reason}, {"data", std::move(data)}}}};
}

CommandObject management_failure(const Error& error) {
    if (error.is(Code::TimeoutOutcomeUnknown) || error.is(Code::CancelledOutcomeUnknown) ||
        error.is(Code::SessionEndedOutcomeUnknown) || error.is(Code::GenerationChangedOutcomeUnknown) ||
        error.is(Code::ReplyOutcomeUnknown)) {
        auto result = error.is(Code::TimeoutOutcomeUnknown)
            ? management_error(-32008, "timeout", &error)
            : management_error(-32018, "operation_failed", &error);
        auto& body = std::get<CommandObject>(result.at("error").value);
        std::get<CommandObject>(body.at("data").value)["outcomeUnknown"] = true;
        return result;
    }
    if (error.is(Code::ModuleTypeNotFound)) {
        return management_error(-32003, "module_type_not_found", &error);
    }
    if (error.is(Code::ModuleNotFound) || error.is(Code::GenerationChanged)) {
        return management_error(-32004, "module_not_found", &error);
    }
    if (error.is(Code::SystemModuleProtected)) {
        return management_error(-32005, "system_module_protected", &error);
    }
    if (error.is(Code::Timeout) || error.is(Code::StartupTimeout)) {
        return management_error(-32008, "timeout", &error);
    }
    if (error.is(Code::Busy)) {
        return management_error(-32009, "busy", &error);
    }
    if (error.is(Code::CapacityExceeded) || error.is(Code::ResourceExhausted)) {
        return management_error(-32011, "capacity_exceeded", &error);
    }
    if (error.is(Code::Closing)) {
        return management_error(-32012, "app_closing", &error);
    }
    if (error.is(Code::NotRunning)) {
        return management_error(-32015, "not_ready", &error);
    }
    if (error.is(Code::NameExists)) {
        return management_error(-32017, "module_name_exists", &error);
    }
    if (error.is(Code::InvalidArgument) || error.is(Code::InvalidName)) {
        return management_error(-32602, "invalid_params", &error);
    }
    return management_error(-32018, "operation_failed", &error);
}

Result<void> ManagementLink::receive(control::Frame frame) {
    std::lock_guard lock(mutex_);
    if (frame.operation != management_version || !frame.request || frame.request >= next_) {
        return std::unexpected(Error{Code::Protocol, Op::Receive});
    }
    // Timed-out callers retire their own slots. Never reuse a number in a Session.
    auto slot = pending_.find(frame.request);
    if (slot != pending_.end()) {
        if (slot->second) {
            return std::unexpected(Error{Code::Protocol, Op::Receive});
        }
        slot->second = std::move(frame.payload);
        changed_.notify_all();
    }
    return {};
}

Result<CommandObject> ManagementLink::call(control::Session& session, std::string_view method,
                                         const CommandObject& params, Deadline deadline) {
    auto bytes = encode_command_object({{"method", method}, {"params", params}},
                                       management_body_limit, management_depth, management_nodes);
    if (!bytes) {
        return std::unexpected(bytes.error());
    }

    std::unique_lock lock(mutex_);
    if (stop_.stop_requested()) {
        return std::unexpected(Error{Code::Closing, Op::Command});
    }
    if (pending_.size() >= management_inflight || next_ == UINT64_MAX) {
        return std::unexpected(Error{Code::Busy, Op::Command});
    }
    if (control::Clock::now() >= deadline) {
        return std::unexpected(Error{Code::Timeout, Op::Command});
    }

    const auto id = next_++;
    auto slot = pending_.try_emplace(id).first;
    control::Frame frame{control::Kind::Request, management_domain, management_version, id};
    frame.payload = std::move(*bytes);
    auto sent = session.send(std::move(frame));
    if (!sent) {
        pending_.erase(slot);
        return std::unexpected(wrap_error(Code::ChannelFailed, Op::Send, sent.error()));
    }

    changed_.wait_until(lock, stop_.get_token(), deadline, [&] {
        return slot->second.has_value();
    });
    auto reply = std::move(slot->second);
    pending_.erase(slot);
    lock.unlock();
    if (!reply) {
        const auto code = stop_.stop_requested() ? Code::CancelledOutcomeUnknown : Code::TimeoutOutcomeUnknown;
        return std::unexpected(Error{code, Op::Command});
    }
    auto decoded = decode_command_object(*reply, management_body_limit, management_depth, management_nodes);
    if (!decoded) {
        return std::unexpected(wrap_error(Code::ReplyOutcomeUnknown, Op::Command, decoded.error()));
    }
    return decoded;
}
}
