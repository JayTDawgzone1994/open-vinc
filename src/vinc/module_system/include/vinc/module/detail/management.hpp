#pragma once

#include <vinc/module/command_reply.hpp>
#include <vinc/time.hpp>
#include <vinc/control/channel.hpp>
#include <condition_variable>

namespace vinc {
class Context;

namespace detail {
inline constexpr std::uint16_t management_domain = 7;
inline constexpr std::uint16_t management_version = 1;
inline constexpr std::size_t management_body_limit = control::max_payload;
inline constexpr std::size_t management_depth = 16;
inline constexpr std::size_t management_nodes = 4096;
inline constexpr std::size_t management_inflight = 32;

Result<CommandObject> management_call(Context&, std::string_view method,
                                      const CommandObject& params, Deadline);
CommandObject management_failure(const Error&);
CommandObject management_error(int code, std::string_view reason, const Error* cause = nullptr);
CommandObject management_diagnostic(const Error&);

// Only HostContext exposes this bridge. Central verifies the registered role and
// authenticated session before dispatch; knowing a MID never grants authority.
class ManagementLink {
public:
    Result<CommandObject> call(control::Session&, std::string_view method,
                               const CommandObject& params, Deadline deadline);
    Result<void> receive(control::Frame frame);
    void stop() {
        stop_.request_stop();
    }
private:
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::stop_source stop_;
    std::uint64_t next_ = 1;
    std::map<std::uint64_t, std::optional<control::Bytes>> pending_;
};
}
}
