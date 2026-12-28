#pragma once
#include <vinc/module/detail/management.hpp>
#include <vinc/module/host/module_manager.hpp>
#include <vinc/param/types.hpp>
#include <atomic>
#include <deque>
#include <thread>

namespace vinc::message_bus::detail {
class BusManager;
}
namespace vinc::param::detail {
class ParamManager;
}

namespace vinc::detail {
struct ModuleEvidence;
namespace management {
using Object = CommandObject;
using Array = CommandArray;
using Value = CommandValue;
template <class T>
const T* field(const Object& p, std::string_view key) {
    auto it = p.find(key);
    if (it == p.end()) {
        return nullptr;
    }
    return std::get_if<T>(&it->second.value);
}
inline std::string text(const Object& p, std::string_view key) {
    const auto* value = field<std::string>(p, key);
    return value ? *value : std::string{};
}
inline Object success(Object result) {
    return {{"result", std::move(result)}};
}
inline Object invalid() {
    return management_error(-32602, "invalid_params");
}
inline Object busy() {
    return management_error(-32009, "busy");
}
std::optional<std::uint64_t> decimal(std::string_view);
bool keys(const Object&, std::initializer_list<std::string_view>);
std::optional<param::Value> parameter_value(const Object&);
Object parameter_entry(std::string_view, const param::Entry&);
Object parameter_failure(const Error&);
Object stop_evidence(const ModuleSnapshot&, bool termination_requested);
}

// Only the manager owns the journal. Session-bound requests are short-lived;
// accepted operations survive a Control host restart until retention expires.
class ManagementService {
public:
    ManagementService(ModuleManager&, message_bus::detail::BusManager&, param::detail::ParamManager&,
                      std::string name, std::string id, bool startup, Deadline created);
    ~ManagementService();
    void submit(const std::shared_ptr<control::Session>&, control::Frame);
    void shutdown();
    void script(std::string state, std::optional<Error> error);
    bool requested() const { return requested_.load(); }

private:
    friend struct ManagementTest;
    struct Input {
        std::shared_ptr<control::Session> session;
        control::Frame frame;
        Deadline deadline;
    };
    struct Operation {
        std::string method;
        CommandObject params;
        std::optional<param::Value> value;
        MID mid = 0;
        // Only an in-flight stop needs evidence past Manager history eviction.
        std::shared_ptr<const ModuleEvidence> stop_pin;
        std::vector<std::string> args;
        CommandObject result;
        Deadline expires = Deadline::max();
    };
    struct Cursor {
        std::string method;
        CommandObject filters;
        std::string after;
        Deadline expires;
        MID module_ceiling = invalid_mid;
    };
    ModuleManager& manager_;
    message_bus::detail::BusManager& bus_;
    param::detail::ParamManager& params_;
    const std::string name_;
    const std::string id_;
    const Deadline created_;
    std::atomic<bool> requested_ = false;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<Input> requests_;
    std::map<std::string, std::shared_ptr<Operation>> journal_;
    using Queue = std::deque<std::shared_ptr<Operation>>;
    Queue actions_;
    Queue writes_;
    std::deque<std::shared_ptr<Operation>> stops_;
    CommandObject script_;
    // Cursors are used exclusively by the dispatcher. Never keep iterators into live data.
    std::map<std::string, Cursor> cursors_;
    std::uint64_t sequence_ = 0;
    std::jthread dispatcher_;
    std::vector<std::jthread> workers_;

    void dispatch(std::stop_token);
    void work(std::stop_token, Queue&);
    CommandObject handle(std::string method, CommandObject params);
    CommandObject admit(const std::string&, CommandObject);
    CommandObject execute(Operation&, std::stop_token);
    CommandObject query(const std::string&, CommandObject);
    CommandObject topics(const std::string&, const CommandObject&, std::string after);
    CommandValue next(std::string method, const CommandObject&, std::string after,
                      MID module_ceiling = invalid_mid);
};
}
