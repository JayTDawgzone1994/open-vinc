#pragma once

// Shared command dispatch for interactive Shell and Tcl.
// The router resolves names and waits for results; callers choose how to schedule that wait.

#include <vinc/module/host/module_manager.hpp>
#include <vinc/shell/detail/command_line.hpp>
#include <vinc/shell/detail/network_params.hpp>
#include <map>
#include <optional>

namespace vinc::shell {
struct CommandReply {
    std::int32_t code = 0;
    bool shutdown = false;
    std::string message;
    bool has_command_data = false;
};

struct CompletionResult {
    std::string input;
    std::size_t replace_start = 0;
    std::vector<std::string> choices;
};

// Rendering is a presentation boundary; dispatch retains numeric errors.
std::string contract_diagnostic_text(std::string_view name, const ModuleContractDiagnostic& diagnostic);

// This subcommand reads central state and does not require a session's error slot.
bool is_health_query(const std::vector<std::string>& arguments);

// Shell owns its builtins. No callback capturing the Shell is stored in ModuleManager.
class CommandRouter {
    enum class Builtin {
        Log,
        Param,
        Debug,
        System,
        Help,
        Exit,
        Script,
        Cancel,
        Session
    };
    ModuleManager& manager_;
    std::shared_ptr<NetworkParams> network_params_;
    bool remote_session_ = false;
    const std::map<std::string, Builtin> builtins_{
        {"ui", Builtin::System},
        {"recorder", Builtin::System},
        {"network", Builtin::System},
        {"param", Builtin::Param},
        {"shell", Builtin::Session},
        {"log", Builtin::Log},
        {"debug", Builtin::Debug},
        {"exit", Builtin::Exit},      {"help", Builtin::Help},      {"srun", Builtin::Script},
        {"scancel", Builtin::Cancel}, {"output", Builtin::Session}, {"disconnect", Builtin::Session},
        {"resume", Builtin::Session}, {"sstatus", Builtin::Session}};

    Result<CommandReply> execute_builtin(Builtin builtin_kind, const std::vector<std::string>& arguments);
    Result<CommandReply> query_health(const std::vector<std::string>& arguments);
    Result<CommandReply> execute_debug(const std::vector<std::string>& arguments, std::stop_token stop);
    Result<CommandReply> execute_system(const std::vector<std::string>& arguments, std::stop_token stop);
    Result<CommandReply> make_help(bool verbose);
    Result<CommandReply> execute_legacy(const std::vector<std::string>& arguments);
    Result<CommandReply> execute_module(MID mid, const std::vector<std::string>& arguments, std::stop_token stop);
    Result<CommandReply> start_module(const std::vector<std::string>& arguments, std::stop_token stop);
    void collect_target_choices(CompletionResult& result);
    Result<void> collect_argument_choices(CompletionResult& result, const ParsedLine& line);

public:
    explicit CommandRouter(ModuleManager& manager, bool remote_session = false,
                           std::shared_ptr<NetworkParams> network_params = {})
        : manager_(manager), network_params_(std::move(network_params)), remote_session_(remote_session) {
    }

    Result<void> initialize();
    bool builtin(std::string_view name) const;
    // Exact builtin help only; Module and script arguments remain their owner's input.
    std::optional<std::string_view> command_help(const std::vector<std::string>& arguments) const;
    std::string contract_notifications(std::uint64_t& cursor);
    std::string param_notifications(std::uint64_t& cursor);
    Result<CommandReply> execute(const std::vector<std::string>& arguments, std::stop_token stop = {});
    Result<CompletionResult> complete(std::string input);
};
}
