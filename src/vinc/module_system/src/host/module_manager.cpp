#include <vinc/message_bus/detail/protocol.hpp>
#include <vinc/module/detail/command_codec.hpp>
#include <vinc/module/detail/module_query_protocol.hpp>
#include <vinc/module/detail/python_launch.hpp>
#include <vinc/log/detail/manager.hpp>
#include <iostream>
#include <vinc/param/detail/manager.hpp>
#include <vinc/rpc/detail/manager.hpp>
#include <vinc/control/detail/receive_wake.hpp>
#include <vinc/module/detail/instance.hpp>
#include <vinc/module/detail/lock_registry.hpp>
#include <vinc/module/detail/manager_access.hpp>
#include <vinc/module/detail/network_settings.hpp>
#include <vinc/module/detail/message_bus_settings.hpp>
#include <vinc/module/detail/log_settings.hpp>
// Central module supervisor: allocate MIDs, approve names, launch through OSAL, wait for Ready,
// route requests, and stop/reap each generation before retiring its Message Bus resources.

#include <vinc/time.hpp>
#include <vinc/config.hpp>
#include <vinc/module/detail/contract_report.hpp>
#include <vinc/module/host/module_manager.hpp>
#include <vinc/module/detail/management_service.hpp>
#include <vinc/module/detail/mid_allocator.hpp>
#include <vinc/module/detail/module_protocol.hpp>
#include <vinc/message_bus/detail/bus_manager.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <limits>
#include <map>
#include <ranges>
#include <mutex>
#include <vinc/osal/random.hpp>
#include <vinc/osal/notification.hpp>
#include <vinc/module/detail/error_protocol.hpp>
#include <set>
#include <stdexcept>
#include <thread>
#ifdef VINC_CONTROL_WAKEUP_TESTING
#include "control_wakeup_hooks.hpp"
#endif
#ifdef VINC_MODULE_TESTING
#include "fault_hooks.hpp"
#endif

namespace vinc {
// An accepted launch can finish and disappear before its caller runs again.
// This one-shot result never owns the Host, process, arguments or registry.
struct detail::ManagerAccess::StartTicket {
    std::mutex mutex;
    std::condition_variable_any changed;
    Deadline deadline{};
    bool settled = false;
    ModuleKeyReceipt receipt{};
    std::optional<Error> error;
};

// Preallocate the diagnostic at admission. Publishing the final snapshot does
// not allocate or move data out from under callers still holding a Record.
struct detail::ModuleEvidence {
    ModuleSnapshot snapshot;
    MID exit_mid{};
    bool termination_requested = false;
    bool normal_completion = false;

    detail::ManagerAccess::ControlSnapshot control_snapshot() const {
        detail::ManagerAccess::ControlSnapshot view{snapshot, termination_requested};
        if (snapshot.mid != exit_mid) {
            view.last_exit.reset();
        }
        return view;
    }
};

namespace {
using Diagnostic = detail::ModuleEvidence;
using namespace std::chrono_literals;
using control::Clock;
using module_system::ErrorCode;
using module_system::ErrorOperation;
using vinc::Deadline;

// Per-record work budget prevents one busy child from monopolizing supervision.
constexpr int control_messages_per_pass = 16;
constexpr auto supervisor_poll_interval = 20ms;
constexpr auto terminate_retry_interval = 1s;
constexpr auto shutdown_observation_grace = 2s;
constexpr auto output_drain_timeout = 2s;
constexpr auto readiness_wait_grace = 1s;
constexpr auto adapter_command_timeout = 5s;
constexpr auto adapter_completion_timeout = 1s;
constexpr auto maximum_policy_timeout = 24h;
constexpr auto maximum_stop_timeout = 60s;
constexpr auto minimum_restart_delay = 100ms;
constexpr std::uint32_t maximum_restart_count = 1000;
// Independent bounds for diagnostics, unprocessed submissions and stack scratch space.
constexpr std::size_t history_capacity = 256;
constexpr std::size_t pending_start_limit = 256;
constexpr std::size_t supervisor_batch = 64;
constexpr std::size_t module_name_limit_bytes = 128;
constexpr int directory_reservation_attempts = 8;
constexpr std::size_t directory_nonce_characters = 12;
constexpr int module_listener_backlog = 4;
// One local Shell plus eight remote Shell subscribers.
constexpr std::size_t output_subscriber_limit = 10;

bool valid_policy(const ModulePolicy& policy) {
    const bool invalid_heartbeat = policy.heartbeat_interval <= 0ms ||
                                   policy.heartbeat_timeout <= policy.heartbeat_interval ||
                                   policy.heartbeat_timeout > maximum_policy_timeout;
    if (invalid_heartbeat) {
        return false;
    }

    const bool invalid_startup =
        policy.startup_timeout <= 0ms || policy.startup_timeout > maximum_policy_timeout;
    if (invalid_startup) {
        return false;
    }

    const bool invalid_stop = policy.stop_timeout <= 0ms || policy.stop_timeout > maximum_stop_timeout;
    if (invalid_stop) {
        return false;
    }

    return policy.restart_delay >= minimum_restart_delay && policy.max_restarts <= maximum_restart_count;
}

bool valid_system_policy(const detail::SystemModuleOptions& options) {
    const bool valid_mode = options.restart_mode == config::SystemModuleRestartMode::Always ||
                            options.restart_mode == config::SystemModuleRestartMode::OnFailure;
    return valid_mode && options.restart_delay >= minimum_restart_delay &&
           options.restart_delay <= maximum_policy_timeout && options.start_limit_interval > 0ms &&
           options.start_limit_interval <= maximum_policy_timeout && options.start_limit_burst > 0 &&
           options.start_limit_burst <= config::system_module_start_limit_burst;
}

Error failure(ErrorCode code, ErrorOperation operation) {
    return Error{code, operation};
}

bool terminal(ModuleState state) {
    return state == ModuleState::Stopped || state == ModuleState::Failed;
}

std::string utf8(const std::filesystem::path& path) {
    const auto encoded_path = path.u8string();
    // Filesystem/UTF-8 boundary: char may inspect char8_t object bytes. Copy the
    // same UTF-8 code units into the control protocol string without transcoding.
    return {reinterpret_cast<const char*>(encoded_path.data()), encoded_path.size()};
}

Result<std::string> nonce() {
    constexpr std::size_t token_bytes = 16;
    std::array<std::byte, token_bytes> bytes;
    auto filled = osal::random_bytes(bytes);
    if (!filled) {
        return std::unexpected(
            wrap_error(ErrorCode::ResourcesUnavailable, ErrorOperation::ReserveDirectory, filled.error()));
    }

    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(token_bytes * 2);
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned>(byte);
        result += hex[value >> 4];
        result += hex[value & 15];
    }
    return result;
}

std::atomic<MID> next_mid{1};

Result<MID> new_mid() {
    return detail::allocate_mid(next_mid);
}

// One logical Module across restarts. Record::mutex protects its current generation.
// Keep pending_request after a caller timeout: the child may still be executing it.
struct Record {
    std::optional<control::Frame> rpc_deferred;
    std::mutex mutex;
    std::condition_variable changed;

    ModuleType module_type;
    std::optional<detail::SystemModuleOptions> system;
    detail::SystemStartWindow start_window;
    std::shared_ptr<Diagnostic> diagnostic = std::make_shared<Diagnostic>();
    ModuleSnapshot& snapshot = diagnostic->snapshot;
    std::shared_ptr<detail::ManagerAccess::StartTicket> ticket;
    MID& exit_mid = diagnostic->exit_mid;
    CommandCatalog command_catalog;
    std::vector<std::string> arguments;

    // Resources owned by the current process generation.
    std::optional<osal::Process> process;
    std::unique_ptr<detail::ContractReportStorage> contract_report;
    std::string notification_name;
    osal::NotificationReceiver notification_creator;
    bool notification_created = false;
    bool& termination_requested = diagnostic->termination_requested;
    bool& normal_completion = diagnostic->normal_completion;

    // Record::mutex keeps the mapping alive. Sample on queries and final
    // exit only, without adding work to periodic supervision.
    void sample_health() {
        if (contract_report) {
            snapshot.health = contract_report->health();
        }
    }

    detail::ManagerAccess::ControlSnapshot control_snapshot() const {
        return diagnostic->control_snapshot();
    }
    std::uint64_t output_capture = 0;
    std::optional<osal::Socket> listener;
    std::filesystem::path socket_path;
    std::shared_ptr<control::Session> session;
    std::string token;

    // Supervision continues independently of callers waiting for a result.
    vinc::Deadline startup_deadline{};
    vinc::Deadline stop_deadline{};
    vinc::Deadline restart_at{};
    vinc::Deadline next_terminate{};
    std::optional<Deadline> fatal_deadline;
    std::optional<Deadline> user_stop_deadline;
    bool fatal_deadline_expired = false;
    bool user_stop = false;
    bool finishing = false;
    bool completed = false;
    bool fault = false;
    bool stop_sent = false;

    bool debug_gate_seen = false;
    bool name_confirmed = false;
    bool startup_rejected = false;
    std::uint64_t last_fault_request = detail::name_registration_request;
    std::optional<control::Frame> name_request;
    std::optional<control::Frame> module_query;

    // At most one command or completion request may be in flight.
    bool pending_waiter = false;
    std::uint64_t next_request = 1;
    std::uint64_t pending_request = 0;
    std::uint64_t pending_generation = 0;
    std::uint16_t pending_operation = 0;
    std::optional<control::Frame> response;
};

// Called under Record::mutex. Names fit the storage reserved at admission.
void settle_start(Record& record, bool ready) {
    auto ticket = std::move(record.ticket);
    if (!ticket) {
        return;
    }
    {
        std::lock_guard lock(ticket->mutex);
        if (ready) {
            ticket->receipt.name.assign(record.snapshot.name);
        } else if (record.snapshot.last_failure && record.snapshot.last_failure->mid == record.snapshot.mid) {
            ticket->error = record.snapshot.last_failure->error;
        } else {
            ticket->error = failure(ErrorCode::NotRunning, ErrorOperation::WaitRunning);
        }
        ticket->settled = true;
    }
    ticket->changed.notify_all();
}

// Role is central-owned metadata, separate from the Plugin's public ModuleType.
struct RegisteredType {
    ModuleType module;
    std::optional<detail::SystemModuleOptions> system;
};

// Lives inside request()'s record lock, including exceptional exits. Once a
// request is queued, only its reply or confirmed exit may release Busy.
struct CommandWaiter {
    Record& record;

    ~CommandWaiter() {
        record.pending_waiter = false;
        if (record.response) {
            record.response.reset();
            record.pending_request = 0;
        }
    }
};

void retire_command(Record& record) {
    // A completed reply belongs to the old waiter, not to the next process.
    // pending_waiter blocks new requests until that waiter leaves its scope.
    if (!record.pending_waiter || !record.response) {
        record.pending_request = 0;
        record.response.reset();
    }
}

bool matches(const Record& record, const ModuleKey& key) {
    if (const auto* mid = std::get_if<MID>(&key)) {
        return *mid && record.snapshot.mid == *mid;
    }

    const auto& name = std::get<std::string>(key);
    return !name.empty() && record.snapshot.name == name;
}

// The first failure for one MID remains primary; cleanup cannot overwrite it.
void save_failure(Record& record, Error error) {
    if (!record.snapshot.last_failure || record.snapshot.last_failure->mid != record.snapshot.mid) {
        record.snapshot.last_failure = ModuleDiagnostic{record.snapshot.mid, error};
    }
}

void save_cleanup(Record& record, Error error) {
    if (!record.snapshot.cleanup_failure || record.snapshot.cleanup_failure->mid != record.snapshot.mid) {
        record.snapshot.cleanup_failure = ModuleDiagnostic{record.snapshot.mid, error};
    }
}

void close_listener(Record& record) {
    record.listener.reset();
    if (!record.socket_path.empty()) {
        std::error_code remove_error;
        std::filesystem::remove(record.socket_path, remove_error);
        if (remove_error) {
            save_cleanup(record, Error{ErrorCode::CleanupFailed, ErrorOperation::CloseEndpoint,
                                       osal::native_error(remove_error)});
        } else {
            record.socket_path.clear();
        }
    }
}

void record_failure(Record& record, Error error) {
    if (record.fatal_deadline) {
        // Secondary channel/observer failures cannot consume the fatal writer's
        // grace. Keep them separate from the original failure and its deadline.
        save_cleanup(record, error);
        return;
    }

    save_failure(record, error);
    const auto now = Clock::now();
    if (record.snapshot.state != ModuleState::Stopping) {
        record.stop_deadline = now;
    } else {
        record.stop_deadline = (std::min)(record.stop_deadline, now);
    }
    record.fault = true;
    record.snapshot.state = ModuleState::Stopping;
    record.changed.notify_all();
}

void request_user_stop(Record& record) {
    if (!record.user_stop) {
        record.user_stop_deadline = Clock::now() + record.module_type.policy.stop_timeout;
    }
    record.user_stop = true;
    if (record.fatal_deadline && record.user_stop_deadline) {
        record.stop_deadline = (std::min)(record.stop_deadline, *record.user_stop_deadline);
    }
    record.changed.notify_all();
}

void observe_contract_failure(Record& record, Deadline now) {
    if (!record.process || !record.contract_report || record.fatal_deadline) {
        return;
    }

    const auto observed = record.contract_report->observe_state();
    if (observed && *observed == detail::ContractReportState::Empty) {
        return;
    }

    auto deadline = record.snapshot.debug ? (Deadline::max)() : now + config::module_fatal_exit_timeout;
    if (record.snapshot.state == ModuleState::Starting) {
        deadline = (std::min)(deadline, record.startup_deadline);
    }
    if (record.snapshot.state == ModuleState::Stopping) {
        deadline = (std::min)(deadline, record.stop_deadline);
    }
    if (record.user_stop_deadline) {
        deadline = (std::min)(deadline, *record.user_stop_deadline);
    }

    record.fatal_deadline = deadline;
    record.stop_deadline = deadline;
    record.fault = true;
    record.snapshot.state = ModuleState::Stopping;
    if (observed) {
        save_failure(record, failure(ErrorCode::ContractViolation, ErrorOperation::ObserveFaultReport));
    } else {
        save_failure(record, observed.error());
    }
    record.changed.notify_all();
}

void preserve_termination_result(Record& record, const Result<osal::TerminateResult>& result,
                                 Deadline now) {
    record.next_terminate = now + terminate_retry_interval;
    if (!result) {
        save_cleanup(record, wrap_error(ErrorCode::TerminateFailed, ErrorOperation::Terminate,
                                        result.error()));
        return;
    }

    if (*result == osal::TerminateResult::Requested) {
        record.termination_requested = true;
    }
}

void terminate_if_due(Record& record, Deadline now) {
    if (!record.process || now < record.stop_deadline) {
        return;
    }
    if (record.fatal_deadline) {
        record.fatal_deadline_expired = true;
    }
    if (now < record.next_terminate) {
        return;
    }

#ifdef VINC_MODULE_TESTING
    const auto terminated = module_system::test::terminate_process(*record.process);
#else
    const auto terminated = record.process->terminate();
#endif
    preserve_termination_result(record, terminated, now);
}

// Each bundle owns partially acquired services until the manager takes ownership.
// Failure unwinds only local owners; no module has been admitted at this stage.
struct ProcessServices {
    std::unique_ptr<control::Service> channels;
    osal::ProcessService processes;
};

Result<ProcessServices> create_process_services() {
    auto channels = control::Service::create_growing();
    if (!channels) {
        return std::unexpected(
            wrap_error(ErrorCode::ServiceFailed, ErrorOperation::Create, channels.error()));
    }
    auto processes = osal::ProcessService::create_growing();
    if (!processes) {
        return std::unexpected(
            wrap_error(ErrorCode::ServiceFailed, ErrorOperation::Create, processes.error()));
    }
    return ProcessServices{std::move(*channels), std::move(*processes)};
}

struct DataServices {
    std::unique_ptr<output_hub::OutputHub> output;
    std::unique_ptr<message_bus::detail::BusManager> bus;
};

Result<DataServices> create_data_services(message_bus::Limits limits,
    std::shared_ptr<detail::ResourceNames> resources, detail::MessageBusSettings& settings) {
    auto output =
        output_hub::OutputHub::create_growing(output_hub::Limits{.max_subscribers = output_subscriber_limit});
    if (!output) {
        return std::unexpected(wrap_error(ErrorCode::OutputFailed, ErrorOperation::Create, output.error()));
    }
    auto bus = message_bus::detail::BusManager::create(limits, std::move(resources),
        [&settings] { return settings.read_publisher_defaults(); },
        [&settings] { return settings.read_topic_limit(); },
        [&settings] { return settings.read_shared_budget(); });
    if (!bus) {
        return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::Create, bus.error()));
    }
    return DataServices{std::move(*output), std::move(*bus)};
}

} // namespace

namespace {
Result<std::unique_ptr<param::detail::ParamManager>> create_param_services(
    detail::LockRegistry& locks, std::shared_ptr<detail::ResourceNames> names) {
    auto descriptor = locks.create();
    if (!descriptor) {
        return std::unexpected(descriptor.error());
    }
    auto storage = param::detail::Storage::create(std::move(names), descriptor->name, descriptor->id);
    if (!storage) {
        return std::unexpected(storage.error());
    }
    return param::detail::ParamManager::create(std::move(*storage));
}
}

struct ModuleManager::Impl {
    // Declared first, destroyed last: admission survives all resource producers.
    std::shared_ptr<detail::Instance> instance;
    std::unique_ptr<detail::LockRegistry> locks;
    mutable std::mutex mutex;
    // Sessions keep weak references. This owner outlives worker and channels;
    // waiting never holds the registry or a Module record mutex.
    std::shared_ptr<control::detail::ReceiveWake> wake =
        std::make_shared<control::detail::ReceiveWake>();
    std::map<std::string, RegisteredType> module_types;
    std::map<MID, std::shared_ptr<Record>> records;
    std::map<std::string, std::shared_ptr<Record>, std::less<>> names;
    std::size_t pending_starts = 0;
    // Ordered by MID for paging, and separately by completion for eviction and name lookup.
    using HistoryEntry = std::shared_ptr<const Diagnostic>;
    std::vector<HistoryEntry> history;
    std::vector<HistoryEntry> completions;
    std::map<std::string, microProgram> programs;
    std::set<std::string> reserved_commands;
    std::unique_ptr<control::Service> channels;
    osal::ProcessService processes;
    // One local Shell plus eight connected remote Shell subscribers.
    std::unique_ptr<output_hub::OutputHub> output;
    std::unique_ptr<param::detail::ParamManager> params;
    std::unique_ptr<detail::MessageBusSettings> bus_settings;
    std::unique_ptr<detail::LogSettings> log_settings;
    // Reverse destruction also protects partial-create rollback: Bus joins
    // before its defaults consumer and the Param worker it may be reading.
    std::unique_ptr<message_bus::detail::BusManager> bus_manager;
    std::unique_ptr<rpc::detail::RpcManager> rpc;
    Deadline created = Clock::now();
    std::unique_ptr<detail::ManagementService> management;
    std::unique_ptr<log::detail::Manager> logs;
    std::string instance_name;
    detail::NetworkStartup network_startup = detail::NetworkStartup::Disabled;
    std::filesystem::path directory;
    std::filesystem::path host_executable;
    std::jthread worker;
    bool closing = false;
    std::atomic<std::uint64_t> contract_revision{0};

    // Registry mutex is held by every caller, including name approval.
    bool system_name(std::string_view name) const {
        return std::ranges::any_of(module_types, [&](const auto& entry) {
            return entry.second.system && entry.second.system->name == name;
        });
    }

    Impl(std::unique_ptr<control::Service> channel_service, osal::ProcessService process_service)
        : channels(std::move(channel_service)), processes(std::move(process_service)) {
        history.reserve(history_capacity);
        completions.reserve(history_capacity);
    }

    ~Impl() {
        // Also rolls back a directory reserved before worker creation failed.
        std::error_code ignored;
        if (!directory.empty()) {
            std::filesystem::remove(directory, ignored);
        }
    }

    Result<void> reserve_socket_directory() {
        std::error_code native;
        const auto parent = std::filesystem::temp_directory_path(native);
        if (native) {
            return std::unexpected(Error{ErrorCode::EndpointFailed, ErrorOperation::ReserveDirectory,
                                         osal::native_error(native)});
        }

        for (int attempt = 0; attempt < directory_reservation_attempts; ++attempt) {
            auto token = nonce();
            if (!token) {
                return std::unexpected(token.error());
            }

            const auto candidate = parent / ("ov-" + token->substr(0, directory_nonce_characters));
            if (std::filesystem::create_directory(candidate, native)) {
                directory = candidate;
                break;
            }
            if (native) {
                return std::unexpected(Error{ErrorCode::EndpointFailed, ErrorOperation::ReserveDirectory,
                                             osal::native_error(native)});
            }
        }
        if (directory.empty()) {
            return std::unexpected(failure(ErrorCode::CapacityExceeded, ErrorOperation::ReserveDirectory));
        }
#ifndef _WIN32
        std::filesystem::permissions(directory, std::filesystem::perms::owner_all,
                                     std::filesystem::perm_options::replace, native);
        if (native) {
            return std::unexpected(Error{ErrorCode::EndpointFailed, ErrorOperation::ReserveDirectory,
                                         osal::native_error(native)});
        }
#endif
        return {};
    }

    // Registry lock precedes record locks. The monitor releases a record before
    // entering name registration, so no record -> registry lock cycle exists.
    std::shared_ptr<Record> find_locked(const ModuleKey& key) const {
        if (const auto* mid = std::get_if<MID>(&key)) {
            auto it = records.find(*mid);
            return it == records.end() ? nullptr : it->second;
        }
        auto it = names.find(std::get<std::string>(key));
        return it == names.end() ? nullptr : it->second;
    }

    static MID history_mid(const HistoryEntry& item) {
        return item->snapshot.mid;
    }

    HistoryEntry history_locked(const ModuleKey& key) const {
        if (const auto* mid = std::get_if<MID>(&key)) {
            auto it = std::ranges::lower_bound(history, *mid, {}, history_mid);
            if (it != history.end() && history_mid(*it) == *mid) {
                return *it;
            }
        } else {
            const auto& name = std::get<std::string>(key);
            if (!name.empty()) {
                for (const auto& item : std::views::reverse(completions)) {
                    if (item->snapshot.name == name) {
                        return item;
                    }
                }
            }
        }
        return {};
    }

    std::shared_ptr<Record> find(const ModuleKey& key, HistoryEntry* prior = nullptr,
                                 MID* target = nullptr) const {
        std::lock_guard lock(mutex);
        auto record = find_locked(key);
        // Only admission and prepare_launch change this ID, both under mutex.
        if (record && target) {
            *target = record->snapshot.mid;
        }
        if (!record && prior) {
            *prior = history_locked(key);
        }
        return record;
    }

    std::optional<ModuleSnapshot> inspect(const ModuleKey& key, HistoryEntry* pin = nullptr) const {
        HistoryEntry prior;
        if (auto record = find(key, &prior)) {
            std::lock_guard record_lock(record->mutex);
            if (!matches(*record, key)) {
                return {};
            }
            if (pin) {
                *pin = record->diagnostic;
            }
            record->sample_health();
            return record->snapshot;
        }
        if (!prior) {
            return {};
        }
        if (pin) {
            *pin = prior;
        }
        return prior->snapshot;
    }

    void erase_history(HistoryEntry item) {
        std::erase(completions, item);
        history.erase(std::ranges::lower_bound(history, history_mid(item), {}, history_mid));
    }

    void release_locked(const Record& record) {
        if (!record.snapshot.name.empty()) {
            names.erase(record.snapshot.name);
        }
        records.erase(record.snapshot.mid);
    }

    void retire(const std::shared_ptr<Record>& record, ModuleState final_state) {
        std::lock_guard registry_lock(mutex);
        std::lock_guard record_lock(record->mutex);
        record->snapshot.state = final_state;
        if (history.size() == history_capacity) {
            erase_history(completions.front());
        }
        auto position = std::ranges::lower_bound(history, record->snapshot.mid, {}, history_mid);
        history.insert(position, record->diagnostic);
        completions.push_back(record->diagnostic);
        release_locked(*record);
        record->changed.notify_all();
    }

    // Capture a high-water MID once. New admissions and rekeyed retries wait
    // for the next pass, so continuous arrivals cannot starve health checks.
    template<class Visit>
    void visit_active(Visit visit) const {
        MID high{};
        {
            std::lock_guard lock(mutex);
            if (records.empty()) {
                return;
            }
            high = records.rbegin()->first;
        }
        MID after{};
        while (after < high) {
            std::array<std::shared_ptr<Record>, supervisor_batch> batch;
            std::size_t count = 0;
            {
                std::lock_guard lock(mutex);
                auto it = records.upper_bound(after);
                while (it != records.end() && it->first <= high && count < batch.size()) {
                    after = it->first;
                    batch[count++] = it->second;
                    ++it;
                }
            }
            if (!count) {
                return;
            }
            for (const auto& item : std::span(batch).first(count)) {
                visit(item);
            }
        }
    }

    // Merge only the requested MID window. Visitors copy data and never call
    // external services. Background scheduling never visits history.
    template<class Visit>
    void read_page(MID after, std::size_t limit, bool include_history, Visit visit) const {
        std::lock_guard lock(mutex);
        auto active = records.upper_bound(after);
        auto past = include_history ? std::ranges::upper_bound(history, after, {}, history_mid) : history.end();
        while (limit && (active != records.end() || past != history.end())) {
            if (past != history.end() && (active == records.end() || history_mid(*past) < active->first)) {
                visit(**past);
                ++past;
            } else {
                std::lock_guard record_lock(active->second->mutex);
                active->second->sample_health();
                visit(*active->second->diagnostic);
                ++active;
            }
            --limit;
        }
    }

    // Rekey atomically under registry -> record, before performing any I/O.
    void prepare_launch(Record& record) {
        if (closing) {
            request_user_stop(record);
        }
        if (record.snapshot.state == ModuleState::Queued) {
            --pending_starts;
            return;
        }
        if (record.user_stop || record.snapshot.state != ModuleState::RestartWaiting ||
            Clock::now() < record.restart_at) {
            return;
        }
        auto mid = new_mid();
        if (!mid) {
            record.startup_rejected = true;
            record.snapshot.restart_failure = mid.error();
            record.snapshot.state = ModuleState::Failed;
            record.snapshot.next_restart.reset();
            record.snapshot.restart_rate_limited = false;
            record.changed.notify_all();
            return;
        }
        auto node = records.extract(record.snapshot.mid);
        node.key() = *mid;
        records.insert(std::move(node));
        record.snapshot.mid = *mid;
        record.snapshot.generation = *mid;
        record.snapshot.health = {};
        record.snapshot.state = ModuleState::Queued;
        record.changed.notify_all();
    }

    // All launch helpers run under Record::mutex. Partial acquisitions stay in
    // Record and are released by finished(); failed launch never abandons supervision.
    Result<void> reset_generation(Record& record) {
        record.snapshot.generation =
            record.snapshot.mid; // Existing wire/Message Bus generation uses this same identity.
        record.name_confirmed = false;
        record.command_catalog = {};
        if (record.system) {
            record.startup_rejected = false;
        }
        record.name_request.reset();
        record.module_query.reset();
        record.snapshot.pid = 0;
        record.snapshot.notifications = {};
        record.termination_requested = false;
        record.fault = false;
        record.finishing = false;
        record.completed = false;
        record.normal_completion = false;
        record.stop_sent = false;
        record.next_terminate = {};
        record.fatal_deadline.reset();
        record.user_stop_deadline.reset();
        record.fatal_deadline_expired = false;
        retire_command(record);
        record.last_fault_request = detail::name_registration_request;
        auto token = nonce();
        if (!token) {
            return std::unexpected(token.error());
        }
        record.token = std::move(*token);
        return {};
    }

    bool prepare_listener(Record& record) {
        // Prepare the control endpoint before starting the child.
        record.socket_path = directory / (std::to_string(record.snapshot.generation) + ".sock");
        auto listener = osal::Socket::open(osal::AddressFamily::Local, osal::SocketType::Stream);
        if (!listener) {
            record_failure(record, wrap_error(ErrorCode::EndpointFailed, ErrorOperation::OpenListener,
                                              listener.error()));
            return false;
        }

        record.listener.emplace(std::move(*listener));

        auto bound = record.listener->bind(osal::LocalEndpoint{utf8(record.socket_path)});
        if (!bound) {
            record_failure(
                record, wrap_error(ErrorCode::EndpointFailed, ErrorOperation::BindListener, bound.error()));
            return false;
        }

        auto listening = record.listener->listen(module_listener_backlog);
        if (!listening) {
            record_failure(record,
                           wrap_error(ErrorCode::EndpointFailed, ErrorOperation::Listen, listening.error()));
            return false;
        }

        if (logs) {
            control::Options options;
            options.generation = record.snapshot.mid;
            options.token = record.token;
            options.heartbeat_timeout_enabled = !record.snapshot.debug;
            options.heartbeat_interval = record.module_type.policy.heartbeat_interval;
            options.heartbeat_timeout = record.module_type.policy.heartbeat_timeout;
            options.handshake_timeout = record.module_type.policy.startup_timeout;
            auto log_listener = logs->listen(record.snapshot.mid, utf8(record.socket_path), options);
            if (!log_listener) {
                logs->diagnostic("Log listener unavailable: " + error_to_string(log_listener.error()));
            }
        }
        return true;
    }

    Result<osal::SpawnOptions> make_spawn_options(const Record& record) {
        const auto& policy = record.module_type.policy;
        osal::SpawnOptions options;
        // Central coordinates shutdown; terminal Ctrl+C must not kill children first.
        options.new_process_group = true;
        options.executable = host_executable;
        options.arguments = {detail::bootstrap::version_marker,
                             utf8(record.socket_path),
                             record.token,
                             std::to_string(record.snapshot.generation),
                             std::to_string(policy.heartbeat_interval.count()),
                             std::to_string(policy.heartbeat_timeout.count()),
                             std::to_string(policy.startup_timeout.count()),
                             std::to_string(policy.stop_timeout.count()),
                             record.module_type.name,
                             record.contract_report->name(),
                             utf8(record.module_type.python ? record.module_type.python->script : record.module_type.library),
                             record.snapshot.debug ? "1" : "0",
                             record.notification_name};
        options.arguments.insert(options.arguments.end(), record.arguments.begin(), record.arguments.end());
        if (record.snapshot.system_enabled) {
            options.arguments.push_back("--enabled");
            options.arguments.push_back(*record.snapshot.system_enabled ? "true" : "false");
        }

        if (record.module_type.python) {
            auto prepared = detail::prepare_python_spawn(options, *record.module_type.python);
            if (!prepared) {
                return std::unexpected(prepared.error());
            }
        }
        return options;
    }

    void spawn_child(Record& record, const osal::SpawnOptions& options) {
        auto child =
            output->spawn(processes, options,
                          record.snapshot.name.empty() ? "starting:" + std::to_string(record.snapshot.mid)
                                                       : record.snapshot.name,
                          record.snapshot.generation);
        if (!child) {
            record_failure(record, wrap_error(ErrorCode::SpawnFailed, ErrorOperation::Spawn, child.error()));
            return;
        }

        record.output_capture = child->capture;
        record.process.emplace(std::move(child->process));
        record.snapshot.pid = record.process->pid();
        if (logs) {
            logs->identify(record.snapshot.mid,
                           record.snapshot.name.empty() ? "starting:" + std::to_string(record.snapshot.mid)
                                                        : record.snapshot.name,
                           record.snapshot.pid);
        }
        record.snapshot.state = ModuleState::Starting;
        record.changed.notify_all();
    }

    Result<void> prepare_notification(Record& record) {
        auto name = instance->reserve_notification();
        if (!name) {
            return std::unexpected(wrap_error(ErrorCode::NotificationFailed,
                                             ErrorOperation::PrepareNotification, name.error()));
        }

        record.notification_name = std::move(*name);
#ifdef VINC_MODULE_TESTING
        module_system::test::checkpoint(module_system::test::Point::NotificationReserved,
                                        nullptr, record.notification_name);
#endif
        auto receiver = osal::NotificationReceiver::create(record.notification_name);
        if (!receiver) {
            return std::unexpected(wrap_error(ErrorCode::NotificationFailed,
                                             ErrorOperation::PrepareNotification, receiver.error()));
        }

        record.notification_creator = std::move(*receiver);
        record.notification_created = true;
        return {};
    }

    // Only called after confirmed exit, or when launch never created a child.
    // A failed cleanup leaves its journal entry for the next admitted central.
    void release_notification(Record& record) {
        if (record.notification_name.empty()) {
            return;
        }

        auto released = record.notification_creator.close();
#ifndef _WIN32
        if (released && record.notification_created) {
            released = osal::NotificationReceiver::unlink_name(record.notification_name);
            if (!released && released.error().is(osal::ErrorCode::NotFound)) {
                released = {};
            }
        }
#endif
        if (released) {
            released = instance->retire(record.notification_name);
        }

        if (!released) {
            save_cleanup(record, wrap_error(ErrorCode::CleanupFailed,
                                             ErrorOperation::CloseNotification, released.error()));
        }

        record.notification_creator = {};
        record.notification_name.clear();
        record.notification_created = false;
    }

    // Each generation gets a fresh MID, token and endpoint before resource acquisition.
    void launch(Record& record) {
        if (record.system) {
            // Count resource/spawn failures as attempts too. No Ready-time reset.
            record.start_window.record_start(Clock::now(), *record.system);
        }
        record.snapshot.next_restart.reset();
        record.snapshot.restart_rate_limited = false;
        auto reset = reset_generation(record);
        if (!reset) {
            record_failure(record, reset.error());
            return;
        }
        if (!prepare_listener(record)) {
            return;
        }

        auto notification = prepare_notification(record);
        if (!notification) {
            record_failure(record, notification.error());
            return;
        }

        std::optional<Error> cleanup;
        auto report = detail::ContractReportStorage::create_reserved(*instance, record.snapshot.mid, cleanup);
        if (!report) {
            if (cleanup) {
                save_cleanup(record, *cleanup);
            }
            record_failure(record, report.error());
            return;
        }
        record.contract_report = std::move(*report);

        auto options = make_spawn_options(record);
        if (!options) {
            record_failure(record, options.error());
            return;
        }
        record.startup_deadline = record.snapshot.debug
                                      ? (Deadline::max)()
                                      : Clock::now() + record.module_type.policy.startup_timeout;
        spawn_child(record, *options);
    }

    // Release the completed run and apply restart policy to the same logical Module.
    // An explicit user stop suppresses restart even if retries remain.
    void finished(Record& record) {
        if (logs) {
            logs->exited(record.snapshot.mid);
            if (record.snapshot.last_failure && record.snapshot.last_failure->mid == record.snapshot.mid) {
                logs->diagnostic("Module stopped: " + record.snapshot.name +
                                     " mid=" + std::to_string(record.snapshot.mid) + " " +
                                     error_to_string(record.snapshot.last_failure->error),
                                 log::Level::Error);
            }
        }
        if (record.session) {
            record.session->close();
        }
        record.session.reset();
        // Pending work belongs to this generation only. Exit can be observed
        // between reading the name request and the registry admission step.
        record.name_request.reset();
        record.module_query.reset();
        record.rpc_deferred.reset();
        settle_start(record, record.normal_completion);
        close_listener(record);

        if (record.process) {
            auto forgotten = processes.forget(record.process->id());
            if (!forgotten) {
                save_cleanup(
                    record, wrap_error(ErrorCode::CleanupFailed, ErrorOperation::Cleanup, forgotten.error()));
            }
            record.process.reset();
        }
        if (record.contract_report) {
            record.sample_health();
            auto closed = record.contract_report->close();
            if (!closed) {
                save_cleanup(record, closed.error());
            }
            if (closed) {
                auto retired = instance->retire(record.contract_report->name());
                if (!retired) {
                    save_cleanup(record, retired.error());
                }
            }
            record.contract_report.reset();
        }
        release_notification(record);
        retire_command(record);
        record.command_catalog = {};

        record.snapshot.debug_waiting = false;
        const bool restart_system = record.system && !record.user_stop && !record.snapshot.restart_failure &&
            (!record.normal_completion || record.system->restart_mode == config::SystemModuleRestartMode::Always);
        const bool restart_user = !record.system && !record.snapshot.debug && !record.user_stop &&
            !record.normal_completion && !record.startup_rejected &&
            record.snapshot.restarts < record.module_type.policy.max_restarts;
        if (restart_system) {
            const auto now = Clock::now();
            const auto delayed = now + record.system->restart_delay;
            const auto eligible = record.start_window.next_start(now, *record.system);
            record.restart_at = (std::max)(delayed, eligible);
            record.snapshot.next_restart = record.restart_at;
            record.snapshot.restart_rate_limited = eligible > delayed;
            // Diagnostic counts saturate; they must never wrap to zero and reuse a MID.
            if (record.snapshot.restarts < (std::numeric_limits<std::uint32_t>::max)()) {
                ++record.snapshot.restarts;
            }
            record.snapshot.state = ModuleState::RestartWaiting;
        } else if (restart_user) {
            ++record.snapshot.restarts;
            record.restart_at = Clock::now() + record.module_type.policy.restart_delay;
            record.snapshot.state = ModuleState::RestartWaiting;
        } else {
            record.snapshot.next_restart.reset();
            record.snapshot.restart_rate_limited = false;
            const bool stopped = record.user_stop || (record.normal_completion && !record.snapshot.restart_failure);
            record.snapshot.state = stopped ? ModuleState::Stopped : ModuleState::Failed;
        }
        record.changed.notify_all();
    }

    void collect_contract_report(Record& record, const osal::ExitStatus& exit) {
        if (!record.contract_report ||
            (record.snapshot.last_contract_failure &&
             record.snapshot.last_contract_failure->mid == record.snapshot.mid)) {
            return;
        }
        auto read = record.contract_report->read_after_exit();
        if (read && !*read && !record.fatal_deadline) {
            return;
        }

        ModuleContractDiagnostic diagnostic;
        diagnostic.mid = record.snapshot.mid;
        diagnostic.pid = record.snapshot.pid;
        diagnostic.exit = exit;
        diagnostic.termination_requested = record.termination_requested;
        diagnostic.exit_deadline_expired = record.fatal_deadline_expired;
        if (read && *read) {
            diagnostic.report = **read;
            save_failure(record, failure(ErrorCode::ContractViolation, ErrorOperation::ObserveExit));
        } else {
            // Once a fatal state was seen, an empty record cannot erase that
            // observation. Do not fabricate a payload from partially written bytes.
            const auto error = read ? failure(ErrorCode::IncompleteFaultReport, ErrorOperation::ReadFaultReport)
                                    : read.error();
            diagnostic.report = std::unexpected(error);
            save_cleanup(record, error);
        }
        // Separate from first-failure precedence: a channel close cannot hide
        // the later recovered root diagnostic. Copies here never allocate.
        diagnostic.sequence = contract_revision.load() + 1;
        record.snapshot.last_contract_failure = diagnostic;
        if (logs && diagnostic.report) {
            const auto& report = *diagnostic.report;
            auto text = "Module contract failure: " + record.snapshot.name +
                        " mid=" + std::to_string(record.snapshot.mid) +
                        " pid=" + std::to_string(record.snapshot.pid) + " reason=" + report.reason.data() +
                        " file=" + report.file.data() + ":" + std::to_string(report.line) +
                        " function=" + report.function.data();
            if (report.has_index) {
                text += " index=" + std::to_string(report.index) + " size=" + std::to_string(report.size);
            }
            logs->diagnostic(std::move(text), log::Level::Error);
        }
        contract_revision.store(diagnostic.sequence);
        record.fault = true;
    }

    // Advance one Module while its record mutex is held; poll for child readiness and exit.
    void tick(Record& record, bool retry_deferred, bool& runnable) {
        const auto now = Clock::now();
        if (terminal(record.snapshot.state)) {
            return;
        }

        if (record.user_stop && !record.process) {
            finished(record);
            return;
        }

        // Start queued work, or wait until a scheduled retry is due.
        if (record.snapshot.state == ModuleState::Queued) {
            launch(record);
        }
        if (record.snapshot.state == ModuleState::RestartWaiting) {
            return;
        }

        // Latch fatal before processing Ready/name messages or channel errors.
        observe_contract_failure(record, Clock::now());
        runnable = receive_control_frames(record, retry_deferred) || runnable;

#ifdef VINC_MODULE_TESTING
        if (record.name_request && record.process) {
            module_system::test::checkpoint(module_system::test::Point::NamePending, &*record.process);
        }
#endif
        // Observe OS exit before retiring any resources shared with the child.
        if (record.process) {
            auto exit_status = record.process->try_wait();
            if (!exit_status) {
                record_failure(record, wrap_error(ErrorCode::ObserveFailed, ErrorOperation::ObserveExit,
                                                  exit_status.error()));
            } else if (*exit_status) {
                // The OSAL worker may have recovered between supervisor ticks.
                // Preserve its first diagnostic before forgetting the OS record.
                if (const auto observed = record.process->observation_error()) {
                    record_failure(record, wrap_error(ErrorCode::ObserveFailed, ErrorOperation::ObserveExit,
                                                      *observed));
                }
                record.snapshot.last_exit = **exit_status;
                record.exit_mid = record.snapshot.mid;
                collect_contract_report(record, **exit_status);
                output->exited(record.output_capture);

                // Only confirmed OS exit permits reclaiming this generation's shared reader leases.
                // A missing heartbeat alone does not prove that the process has stopped touching memory.
                auto recovered = locks->exited(record.snapshot.mid);
                if (!recovered) {
                    save_cleanup(record, recovered.error());
                }
                bus_manager->exited(record.snapshot.generation);
                params->exited(record.snapshot.mid);
                rpc->exited(record.snapshot.mid);
                record.normal_completion = record.completed && !record.fault &&
                    (**exit_status).kind == osal::ExitKind::Code && (**exit_status).value == 0;
                if (!record.user_stop && !record.fault && !record.normal_completion) {
                    save_failure(record, failure(ErrorCode::ProcessExited, ErrorOperation::ObserveExit));
                }
                finished(record);
                return;
            }
        }
        if (record.fault && !record.process) {
            finished(record);
            return;
        }

        if (record.fatal_deadline) {
            // A contract failure bypasses user cleanup. Never send Stop to a
            // runtime whose application thread may already be irrecoverably stuck.
            terminate_if_due(record, now);
            return;
        }

        // Request graceful stop, then ask the OS to terminate after the deadline.
        if (record.user_stop || record.fault || record.finishing) {
            rpc->stopping(record.snapshot.mid);
            if (record.snapshot.state != ModuleState::Stopping) {
                record.snapshot.state = ModuleState::Stopping;
                record.stop_deadline = now + record.module_type.policy.stop_timeout;
                record.changed.notify_all();
            }
            if (!record.finishing && !record.stop_sent && record.session && record.session->state() == control::State::Open) {
                auto sent = record.session->send({control::Kind::Event, detail::lifecycle, detail::stop});
                record.stop_sent = bool(sent);
                if (!sent) {
                    save_cleanup(record,
                                 wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Stop, sent.error()));
                }
            }
            terminate_if_due(record, now);
            return;
        }

        // Accept the child's control connection once per process generation.
        if (record.listener && !record.session) {
            auto accepted = record.listener->try_accept();
            if (accepted) {
                control::Options options;
                options.heartbeat_timeout_enabled = !record.snapshot.debug;
                options.generation = record.snapshot.generation;
                options.token = record.token;
                options.heartbeat_interval = record.module_type.policy.heartbeat_interval;
                options.heartbeat_timeout = record.module_type.policy.heartbeat_timeout;
                options.handshake_timeout = record.module_type.policy.startup_timeout;
                auto attached = channels->attach(std::move(*accepted), options);
                if (!attached) {
                    record_failure(record, wrap_error(ErrorCode::ChannelFailed, ErrorOperation::AttachChannel,
                                                      attached.error()));
                    return;
                }

                record.session = *attached;
                control::detail::ReceiveWakeAccess::bind(*record.session, wake);
#ifdef VINC_CONTROL_WAKEUP_TESTING
                test::control_wakeup::attached(record.session);
#endif
                close_listener(record);
            } else if (!(accepted.error().is(vinc::osal::ErrorCode::WouldBlock))) {
                record_failure(
                    record, wrap_error(ErrorCode::EndpointFailed, ErrorOperation::Accept, accepted.error()));
                return;
            }
        }

        if (record.snapshot.state == ModuleState::Starting && now >= record.startup_deadline) {
            record_failure(record, failure(ErrorCode::StartupTimeout, ErrorOperation::Ready));
        }
    }

    // First admission and deferred retry use the same downstream boundary.
    // The frame remains owned by this layer until admission succeeds.
    Result<void> submit_rpc(Record& record, const control::Frame& frame) {
#ifdef VINC_CONTROL_WAKEUP_TESTING
        test::control_wakeup::before_rpc_submit(*rpc, record.snapshot.mid, frame);
#endif
        auto result = rpc->submit(record.snapshot.mid, frame);
#ifdef VINC_CONTROL_WAKEUP_TESTING
        test::control_wakeup::after_rpc_submit(record.snapshot.mid, frame, result);
#endif
        return result;
    }

    // Caller retains Record::mutex across the entire batch. Name claims are only
    // queued here; register_name() later takes registry -> record locks in that order.
    bool receive_control_frames(Record& record, bool retry_deferred) {
        if (record.rpc_deferred) {
            // A full downstream queue is not runnable inbox work. Other
            // Sessions' notifications must not turn this retry into a spin.
            if (!retry_deferred) {
                return false;
            }
            auto submitted = submit_rpc(record, *record.rpc_deferred);
            if (!submitted) {
                if (submitted.error().is(rpc::ErrorCode::QueueFull)) {
                    return false;
                }
                record_failure(record, wrap_error(ErrorCode::RpcFailed, ErrorOperation::Receive,
                                                  submitted.error()));
            }
            record.rpc_deferred.reset();
        }
        int messages_processed = 0;
        // Bound each pass so a busy Module cannot monopolize the supervisor.
        if (record.session) {
            while (messages_processed < control_messages_per_pass) {
                auto received = record.session->try_receive();
                if (!received) {
                    if (record.fatal_deadline || (!record.user_stop && !record.fault && !record.finishing)) {
                        record_failure(record, wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Receive,
                                                          received.error()));
                    }
                    break;
                }

                if (!*received) {
                    break;
                }

                auto frame = std::move(**received);
                ++messages_processed;
                const bool command_response =
                    frame.kind == control::Kind::Response && frame.domain == detail::commands;
                if (record.fatal_deadline && !command_response) {
                    // Drain bounded input without starting new work or accepting
                    // Ready. Replies already received still belong to their waiter.
                    continue;
                }
                if (frame.kind == control::Kind::Event && frame.domain == detail::lifecycle &&
                    frame.operation == detail::notification_health) {
                    control::Reader reader(frame.payload);
                    auto status = detail::decode_notifications(reader);
                    if (frame.request || !status || !reader.done() || !status->observed) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Receive));
                        break;
                    }
                    record.snapshot.notifications = *status;
                } else if (frame.kind == control::Kind::Event && frame.domain == detail::lifecycle &&
                    frame.operation == detail::debug_waiting) {
                    if (!record.snapshot.debug || record.debug_gate_seen || !frame.payload.empty() ||
                        record.snapshot.state != ModuleState::Starting || record.name_confirmed) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::WaitDebugReady));
                        break;
                    }
                    record.debug_gate_seen = true;
                    record.snapshot.debug_waiting = true;
                    record.changed.notify_all();
                } else if (frame.kind == control::Kind::Request && frame.domain == detail::lifecycle &&
                           (frame.operation == detail::finishing || frame.operation == detail::completed)) {
                    receive_completion(record, frame);
                } else if (frame.kind == control::Kind::Request && frame.domain == detail::lifecycle &&
                    frame.operation == detail::report_failure) {
                    receive_failure(record, frame);
                } else if (frame.kind == control::Kind::Request && frame.domain == detail::lifecycle &&
                           frame.operation == detail::attach_lock) {
                    receive_lock_request(record, frame);
                } else if (frame.kind == control::Kind::Request && frame.domain == detail::lifecycle &&
                           frame.operation == detail::list_modules) {
                    if (!record.name_confirmed || !frame.request) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::ListModules));
                        break;
                    }
                    if (record.module_query) {
                        control::Frame response{control::Kind::Response, detail::lifecycle,
                            detail::list_modules, frame.request};
                        response.payload = detail::encode_failure(Error{ErrorCode::Busy, ErrorOperation::ListModules});
                        (void)record.session->send(std::move(response));
                    } else {
                        // Collection needs other Record locks; defer until tick releases this lock.
                        record.module_query = std::move(frame);
                    }
                } else if (frame.domain == detail::management_domain) {
                    // No record or registry lock may be held across a management operation.
                    if (!record.system || record.system->name != "control" ||
                        record.module_type.name != "vincControl" || !record.name_confirmed ||
                        frame.kind != control::Kind::Request || !frame.request ||
                        frame.operation != detail::management_version || !management) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Receive));
                        break;
                    }
                    if (!record.fault && !record.user_stop && !record.finishing) {
                        management->submit(record.session, std::move(frame));
                    }
                } else if (frame.domain == rpc::detail::domain) {
                    if (!record.name_confirmed) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Receive));
                        break;
                    }
                    auto submitted = submit_rpc(record, frame);
                    if (!submitted) {
                        if (submitted.error().is(rpc::ErrorCode::QueueFull)) {
                            record.rpc_deferred = std::move(frame);
                            break;
                        }
                        record_failure(record, wrap_error(ErrorCode::RpcFailed, ErrorOperation::Receive,
                                                          submitted.error()));
                        break;
                    }
                } else if (frame.domain == param::detail::domain) {
                    if (!record.name_confirmed || record.fault || record.user_stop || record.finishing) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::AccessParam));
                        break;
                    }
                    const auto operation = frame.operation;
                    const auto request = frame.request;
                    auto submitted = params->submit(record.snapshot.mid, record.session, std::move(frame));
                    if (!submitted) {
                        if (submitted.error().is(param::ErrorCode::CapacityExceeded)) {
                            control::Frame response{control::Kind::Response, param::detail::domain, operation, request};
                            response.payload = param::detail::encode_failure(submitted.error());
                            (void)record.session->send(std::move(response));
                        } else {
                            record_failure(record, wrap_error(ErrorCode::ParamFailed, ErrorOperation::Receive,
                                                              submitted.error()));
                            break;
                        }
                    }
                } else if (frame.domain == message_bus::detail::message_bus_domain) {
                    if (!record.name_confirmed) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Receive));
                        break;
                    }

                    const auto operation = frame.operation;
                    const auto request = frame.request;
                    // Authority follows the centrally registered System record and
                    // its authenticated session, never an identity in a Bus frame.
                    const bool network_service = record.system && record.system->name == "network" &&
                                                 record.module_type.name == "vincNetwork";
                    auto submitted = bus_manager->submit(record.snapshot.generation, record.snapshot.name,
                                                         record.session, std::move(frame), record.notification_name,
                                                         network_service);
                    const bool retryable = message_bus::detail::browsing_operation(operation) ||
                                           operation == message_bus::detail::PrepareNotificationFlag ||
                                           operation == message_bus::detail::CheckSource;
                    if (!submitted && retryable &&
                        submitted.error().is(message_bus::ErrorCode::CapacityExceeded)) {
                        control::Frame response{control::Kind::Response, message_bus::detail::message_bus_domain,
                            operation, request};
                        response.payload = message_bus::detail::encode_failure(submitted.error());
                        (void)record.session->send(std::move(response));
                    } else if (!submitted) {
                        record_failure(record, wrap_error(ErrorCode::BusFailed, ErrorOperation::Receive,
                                                          submitted.error()));
                        break;
                    }
                } else if (frame.kind == control::Kind::Request && frame.domain == detail::lifecycle &&
                           frame.operation == detail::register_name) {
                    if (record.name_confirmed || record.name_request ||
                        frame.request != detail::name_registration_request ||
                        record.snapshot.state != ModuleState::Starting) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::RegisterName));
                        break;
                    }

                    // Name registration needs the registry lock, after tick releases this record.
                    record.name_request = std::move(frame);
                } else if (frame.kind == control::Kind::Event && frame.domain == detail::lifecycle &&
                           frame.operation == detail::ready) {
                    auto catalog = detail::decode_ready(frame.payload, record.snapshot.name);
                    if (!record.name_confirmed || !catalog ||
                        record.snapshot.state != ModuleState::Starting) {
                        record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Ready));
                        break;
                    }

                    // Ready proves the Host opened its own endpoints before user code.
                    // Central never waits on this receiver; it only bridges handoff lifetime.
                    auto closed = record.notification_creator.close();
                    if (!closed) {
                        save_cleanup(record, wrap_error(ErrorCode::CleanupFailed,
                                                        ErrorOperation::CloseNotification, closed.error()));
                    }

                    record.command_catalog = std::move(*catalog);
                    record.snapshot.state = ModuleState::Running;
                    settle_start(record, true);
#ifdef VINC_MODULE_TESTING
                    module_system::test::checkpoint(module_system::test::Point::NotificationReady,
                                                    &*record.process, record.notification_name);
#endif
                    record.changed.notify_all();
                } else if (frame.kind == control::Kind::Response && frame.domain == detail::commands) {
                    if (record.pending_request == frame.request &&
                        record.pending_operation == frame.operation) {
                        if (record.pending_waiter) {
                            // A response can only settle the request of this session.
                            if (record.pending_generation != record.snapshot.generation) {
                                continue;
                            }
                            record.response = std::move(frame);
#ifdef VINC_MODULE_TESTING
                            module_system::test::checkpoint(module_system::test::Point::ResponseSaved,
                                                            &*record.process);
#endif
                        } else {
                            record.pending_request = 0;
                        }
                        record.changed.notify_all();
                    } // A timed-out request stays busy until its reply or process exit.
                } else {
                    record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Receive));
                    break;
                }
            }
        }
        // One extra empty scan is harmless. Never dequeue a seventeenth frame
        // just to inspect readiness, and never reclassify deferred work as ready.
        return messages_processed == control_messages_per_pass && !record.rpc_deferred && !record.fault;
    }

    void receive_lock_request(Record& record, const control::Frame& frame) {
        control::Reader reader(frame.payload);
        const auto version = reader.u32();
        const auto id = reader.u64();
        if (!reader.done() || version != detail::lock_protocol_version || !frame.request ||
            !record.name_confirmed) {
            record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::AccessLock));
            return;
        }
        auto descriptor = (record.user_stop || record.fault || record.finishing)
            ? Result<detail::LockDescriptor>(std::unexpected(failure(ErrorCode::Closing, ErrorOperation::AccessLock)))
            : locks->descriptor(id);
        control::Frame response{control::Kind::Response, detail::lifecycle, detail::attach_lock, frame.request};
        if (!descriptor) {
            response.payload = detail::encode_failure(descriptor.error());
        } else {
            control::put_u32(response.payload, detail::result_success);
            control::put_u32(response.payload, detail::lock_protocol_version);
            control::put_u64(response.payload, descriptor->id);
            control::put_u64(response.payload, record.snapshot.mid);
            auto encoded = control::put_string(response.payload, descriptor->name);
            if (!encoded) {
                record_failure(record, wrap_error(ErrorCode::Protocol, ErrorOperation::AccessLock, encoded.error()));
                return;
            }
        }
        auto sent = record.session->send(std::move(response));
        if (!sent) {
            record_failure(record, wrap_error(ErrorCode::ChannelFailed, ErrorOperation::AccessLock, sent.error()));
        }
    }

    void receive_completion(Record& record, const control::Frame& frame) {
        const bool beginning = frame.operation == detail::finishing;
        const bool invalid_phase = beginning ? (record.finishing ||
            (record.snapshot.state != ModuleState::Running && !record.user_stop)) :
            (!record.finishing || record.completed);
        if (invalid_phase || frame.request != detail::completion_request || !frame.payload.empty()) {
            record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::Finish));
            return;
        }
        if (beginning) {
            record.finishing = true;
            if (record.snapshot.state != ModuleState::Stopping) {
                record.stop_deadline = Clock::now() + record.module_type.policy.stop_timeout;
            }
            record.snapshot.state = ModuleState::Stopping;
        } else {
            record.completed = true;
        }
        // Completion is provisional until OS exit. Faults always keep precedence.
        auto acknowledged = record.session->send(
            {control::Kind::Response, detail::lifecycle, frame.operation, frame.request});
        if (!acknowledged) {
            record_failure(record, wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Finish,
                                              acknowledged.error()));
        }
        record.changed.notify_all();
    }

    void receive_failure(Record& record, const control::Frame& frame) {
        if (frame.request <= record.last_fault_request || frame.payload.size() < detail::result_tag_bytes) {
            record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::ReportFailure));
            return;
        }

        control::Reader reader(frame.payload);
        const auto role = reader.u32();
        auto reported =
            detail::decode_error(std::span<const std::byte>(frame.payload).subspan(detail::result_tag_bytes));
        if (!reported || role > detail::cleanup_failure || reported->domain != ErrorDomain::ModuleSystem) {
            record_failure(record, failure(ErrorCode::Protocol, ErrorOperation::ReportFailure));
            return;
        }

        record.last_fault_request = frame.request;
        if (role == detail::cleanup_failure) {
            record.fault = true;
            save_cleanup(record, *reported);
        } else {
            save_failure(record, *reported);
            record.fault = true;
        }
        // Leave enough time for on_stop and the diagnostic acknowledgement to finish.
        if (record.snapshot.state != ModuleState::Stopping) {
            record.snapshot.state = ModuleState::Stopping;
            record.stop_deadline = Clock::now() + record.module_type.policy.stop_timeout;
        }
        auto sent = record.session->send(
            {control::Kind::Response, detail::lifecycle, detail::report_failure, frame.request});
        if (!sent) {
            save_cleanup(record,
                         wrap_error(ErrorCode::ChannelFailed, ErrorOperation::ReportFailure, sent.error()));
        }
        record.changed.notify_all();
    }

    Result<control::Bytes> collect_modules(const control::Frame& request) {
        control::Reader reader(request.payload);
        const auto version = reader.u32();
        const auto after = reader.u64();
        if (!reader.done() || version != detail::module_query_version || after >= central_owner) {
            return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::ListModules});
        }

        ModulePage page;
        page.modules.reserve(detail::modules_per_page + 1);
        read_page(after, detail::modules_per_page + 1, true, [&](const Diagnostic& item) {
            const auto& snapshot = item.snapshot;
            page.modules.push_back(ModuleInfo{snapshot.mid, snapshot.name,
                snapshot.module_type, snapshot.state, snapshot.notifications, snapshot.health});
        });
        if (page.modules.size() > detail::modules_per_page) {
            page.modules.pop_back();
            page.next = page.modules.back().mid;
        }
        return detail::encode_module_page(std::move(page));
    }

    void process_module_query(const std::shared_ptr<Record>& record) {
        std::optional<control::Frame> request;
        std::shared_ptr<control::Session> session;
        {
            std::lock_guard record_lock(record->mutex);
            request.swap(record->module_query);
            session = record->session;
        }
        if (!request || !session) {
            return;
        }

        // Only one Record mutex is held at a time. A query allocation failure is
        // a recoverable diagnostic failure, not a failure of the Module supervisor.
        Result<control::Bytes> body;
        try {
            body = collect_modules(*request);
        } catch (const std::bad_alloc&) {
            body = std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::ListModules});
        }
        control::Frame response{control::Kind::Response, detail::lifecycle, detail::list_modules, request->request};
        if (body) {
            control::put_u32(response.payload, detail::result_success);
            response.payload.insert(response.payload.end(), body->begin(), body->end());
        } else {
            response.payload = detail::encode_failure(body.error());
        }
        (void)session->send(std::move(response));
    }

    void register_name(const std::shared_ptr<Record>& record) {
        std::lock_guard registry_lock(mutex);
        std::lock_guard record_lock(record->mutex);
        if (!record->name_request || !record->process || !record->session ||
            record->snapshot.state != ModuleState::Starting || record->fault || record->user_stop || closing) {
            return;
        }

#ifdef VINC_MODULE_TESTING
        if (!record->session || !record->process) {
            module_system::test::checkpoint(module_system::test::Point::InvalidNameDispatch);
        }
#endif
        auto request = std::move(*record->name_request);
        record->name_request.reset();
        control::Reader reader(request.payload);
        auto name = reader.string();
        std::optional<Error> rejection;

        if (!reader.done() || name.empty() || name.size() > module_name_limit_bytes ||
            !param::valid_segment(name)) {
            rejection = failure(ErrorCode::InvalidName, ErrorOperation::RegisterName);
        } else if (!record->snapshot.name.empty() && name != record->snapshot.name) {
            rejection = failure(ErrorCode::RestartNameChanged, ErrorOperation::RegisterName);
        } else if (record->system && name == record->system->name) {
            // Only this trusted registration may occupy its reserved command name.
        } else if (name == "vinc" || name == "param" || system_name(name) || reserved_commands.contains(name) || module_types.contains(name) ||
                   programs.contains(name)) {
            rejection = failure(ErrorCode::NameReserved, ErrorOperation::RegisterName);
        }

        auto owner = names.find(name);
        if (!rejection && owner != names.end() && owner->second != record) {
            rejection = failure(ErrorCode::NameExists, ErrorOperation::RegisterName);
        }

        control::Frame response{control::Kind::Response, detail::lifecycle, detail::register_name,
                                request.request};
        if (rejection) {
            response.payload = detail::encode_failure(*rejection);
        } else {
            control::put_u32(response.payload, detail::result_success);
            auto encoded = control::put_string(response.payload, name);
            if (!encoded) {
                record_failure(
                    *record, wrap_error(ErrorCode::Protocol, ErrorOperation::RegisterName, encoded.error()));
                return;
            }
        }
        if (!rejection) {
            // Publish the name while admission remains locked, before acknowledging it.
            output->set_name(record->output_capture, name);
            names.try_emplace(name, record);
            record->snapshot.name = std::move(name);
            record->name_confirmed = true;
            params->admit(record->snapshot.mid, record->snapshot.name);
            rpc->admit(record->snapshot.mid, record->snapshot.name, record->session);
            if (logs) {
                logs->identify(record->snapshot.mid, record->snapshot.name, record->snapshot.pid);
            }
        } else {
            save_failure(*record, *rejection);
            settle_start(*record, false);
            record->startup_rejected = true;
            record->fault = true;
            record->snapshot.state = ModuleState::Stopping;
            record->stop_deadline = Clock::now() + record->module_type.policy.stop_timeout;
        }

        auto sent = record->session->send(std::move(response));
        if (!sent) {
            record_failure(*record, wrap_error(ErrorCode::ChannelFailed, ErrorOperation::Send, sent.error()));
        }
        record->changed.notify_all();
    }

    void service_record(const std::shared_ptr<Record>& record, bool retry_deferred, bool& runnable) {
        bool pending_name = false;
        bool pending_query = false;
        std::optional<ModuleState> final_state;
        {
            std::unique_lock record_lock(record->mutex);
            const auto state = record->snapshot.state;
            if (state == ModuleState::Queued ||
                (state == ModuleState::RestartWaiting && Clock::now() >= record->restart_at)) {
                record_lock.unlock();
                std::lock_guard registry_lock(mutex);
                record_lock.lock();
                prepare_launch(*record);
            }
            tick(*record, retry_deferred, runnable);
            pending_name = record->name_request.has_value();
            pending_query = record->module_query.has_value();
            if (!record->system && !record->process && terminal(record->snapshot.state)) {
                // Do not expose a terminal state while this entry still occupies
                // the active index. Commit the state and transfer under both locks.
                final_state = record->snapshot.state;
                record->snapshot.state = ModuleState::Stopping;
            }
        }
        if (final_state) {
            retire(record, *final_state);
            return;
        }
        if (pending_name) {
            register_name(record);
        }
        if (pending_query) {
            process_module_query(record);
        }
    }

    void supervise_pass(bool retry_deferred, bool& runnable) {
        visit_active([&](const auto& record) {
            try {
                service_record(record, retry_deferred, runnable);
            } catch (const std::system_error& error) {
                std::lock_guard lock(record->mutex);
                record_failure(*record, Error{ErrorCode::SupervisorFailed, ErrorOperation::Supervise,
                                              osal::native_error(error.code())});
            } catch (const std::bad_alloc&) {
                std::lock_guard lock(record->mutex);
                record_failure(*record, failure(ErrorCode::ResourceExhausted, ErrorOperation::Supervise));
            } catch (...) {
                std::lock_guard lock(record->mutex);
                record_failure(*record, failure(ErrorCode::SupervisorFailed, ErrorOperation::Supervise));
            }
        });
    }

    void monitor(std::stop_token token) {
        auto health_deadline = Clock::now();
        while (!token.stop_requested()) {
            // Consume before scanning: a signal during the scan remains pending
            // for wait_until. Traffic cannot postpone the absolute fallback.
            wake->consume();
            const auto now = Clock::now();
            const bool retry_deferred = now >= health_deadline;
            if (retry_deferred) {
                health_deadline = now + supervisor_poll_interval;
            }
            bool runnable = false;
#ifdef VINC_CONTROL_WAKEUP_TESTING
            test::control_wakeup::pass_started(retry_deferred, health_deadline);
#endif
            supervise_pass(retry_deferred, runnable);
            if (runnable) {
                continue;
            }
#ifdef VINC_CONTROL_WAKEUP_TESTING
            // The bounded test gate owns no registry/record/peer lock.
            test::control_wakeup::before_wait();
#endif
            const auto waited = wake->wait_until(health_deadline, token);
#ifdef VINC_CONTROL_WAKEUP_TESTING
            test::control_wakeup::after_wait(
                !waited && waited.error().is(control::ErrorCode::Timeout)
                    ? std::cv_status::timeout : std::cv_status::no_timeout);
#else
            (void)waited;
#endif
        }
    }

    // Allow one outstanding command/completion per Module. Capture its generation before
    // waiting, and never replay the request if timeout, cancellation or restart loses the result.
    Result<control::Frame> request(const ModuleKey& key, std::uint16_t operation,
                                   std::vector<std::string> args, Deadline deadline,
                                   std::stop_token stop = {}, std::optional<bool> enabled = {}) {
        const auto action = operation == detail::execute ? ErrorOperation::Command : ErrorOperation::Complete;
        if (stop.stop_requested()) {
            return std::unexpected(failure(ErrorCode::Cancelled, action));
        }

        HistoryEntry prior;
        MID target{};
        auto record = find(key, &prior, &target);
        if (!record) {
            return std::unexpected(failure(prior ? ErrorCode::NotRunning : ErrorCode::ModuleNotFound, action));
        }
        auto payload = control::encode_arguments(args);
        if (!payload) {
            return std::unexpected(wrap_error(ErrorCode::InvalidArgument, action, payload.error()));
        }

        std::unique_lock record_lock(record->mutex);
        if (record->snapshot.mid != target) {
            return std::unexpected(failure(ErrorCode::GenerationChanged, action));
        }
        if (enabled && (!record->system || !record->snapshot.system_enabled)) {
            return std::unexpected(failure(ErrorCode::InvalidArgument, action));
        }
        if (record->snapshot.state != ModuleState::Running || record->user_stop) {
            return std::unexpected(failure(ErrorCode::NotRunning, action));
        }
        if (record->pending_request || record->pending_waiter) {
            return std::unexpected(failure(ErrorCode::Busy, action));
        }
        if (Clock::now() >= deadline) {
            return std::unexpected(failure(ErrorCode::Timeout, action));
        }
        if (!record->next_request) {
            return std::unexpected(failure(ErrorCode::RequestIdExhausted, action));
        }

        const auto request_id = record->next_request++;
        const auto generation = record->snapshot.generation;
        record->pending_request = request_id;
        record->pending_generation = generation;
        record->pending_operation = operation;
        record->response.reset();
        record->pending_waiter = true;
        CommandWaiter waiter{*record};
        Result<void> sent;
        try {
#ifdef VINC_MODULE_TESTING
            module_system::test::checkpoint(module_system::test::Point::BeforeSend);
#endif
            sent = record->session->send(
                {control::Kind::Request, detail::commands, operation, request_id, std::move(*payload)});
        } catch (const std::bad_alloc&) {
            // Session::send allocates only before enqueue succeeds. Its queued
            // byte accounting and wake path do not allocate; nothing was sent.
            record->pending_request = 0;
            throw;
        }
        if (!sent) {
            record->pending_request = 0;
            record->pending_waiter = false;
            return std::unexpected(wrap_error(ErrorCode::ChannelFailed, action, sent.error()));
        }
        if (enabled) {
            // Enqueue and intent update share the generation lock. A timeout
            // cannot lose the desired state, and a rejected send does not change it.
            record->snapshot.system_enabled = *enabled;
        }
#ifdef VINC_MODULE_TESTING
        module_system::test::checkpoint(module_system::test::Point::AfterSend);
#endif

        while (!record->response && !record->user_stop && record->snapshot.state == ModuleState::Running &&
               record->snapshot.generation == generation && !stop.stop_requested() &&
               Clock::now() < deadline) {
            record->changed.wait_until(record_lock,
                                       (std::min)(deadline, Clock::now() + supervisor_poll_interval));
        }
        // A received response settles the result even if shutdown was requested concurrently.
        if (record->response && record->response->request == request_id &&
            record->pending_generation == generation) {
            record->pending_request = 0;
            auto response = std::move(*record->response);
            record->response.reset();
            return response;
        }
        if (record->snapshot.generation != generation) {
            return std::unexpected(failure(ErrorCode::GenerationChangedOutcomeUnknown, action));
        }
        if (record->user_stop || record->snapshot.state != ModuleState::Running) {
            if (record->snapshot.last_failure && record->snapshot.last_failure->mid == generation) {
                return std::unexpected(wrap_error(ErrorCode::SessionEndedOutcomeUnknown, action,
                                                  record->snapshot.last_failure->error));
            }
            return std::unexpected(failure(ErrorCode::SessionEndedOutcomeUnknown, action));
        }
        if (stop.stop_requested()) {
            return std::unexpected(failure(ErrorCode::CancelledOutcomeUnknown, action));
        }
        // The supervisor retains Busy until a late response or confirmed process exit.
        return std::unexpected(failure(ErrorCode::TimeoutOutcomeUnknown, action));
    }
};

std::uint64_t ModuleManager::contract_diagnostic_revision() const noexcept {
    return impl_->contract_revision.load();
}

// Manager lifetime and shared services.

ModuleManager::ModuleManager(std::unique_ptr<Impl> implementation) noexcept
    : impl_(std::move(implementation)) {
}

Result<std::unique_ptr<ModuleManager>> ModuleManager::create(message_bus::Limits limits, std::filesystem::path host_executable) {
    return detail::ManagerAccess::create(std::string("open-vinc"), limits, std::move(host_executable));
}

Result<std::unique_ptr<ModuleManager>> detail::ManagerAccess::create(std::string name, message_bus::Limits limits, std::filesystem::path host_executable) {
    try {
        if (!host_executable.is_absolute()) {
            return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::Create));
        }

        auto instance = detail::Instance::create(name);
        if (!instance) {
            return std::unexpected(instance.error());
        }
        auto process_services = create_process_services();
        if (!process_services) {
            return std::unexpected(process_services.error());
        }
        auto implementation = std::make_unique<ModuleManager::Impl>(
            std::move(process_services->channels), std::move(process_services->processes));
        implementation->instance = std::move(*instance);
        implementation->locks = std::make_unique<detail::LockRegistry>(implementation->instance);
        implementation->instance_name = std::move(name);
        auto parameters = create_param_services(*implementation->locks, implementation->instance);
        if (!parameters) {
            return std::unexpected(
                wrap_error(ErrorCode::ParamFailed, ErrorOperation::Create, parameters.error()));
        }
        implementation->params = std::move(*parameters);
        implementation->bus_settings = std::make_unique<detail::MessageBusSettings>(*implementation->params, limits);
        implementation->log_settings = std::make_unique<detail::LogSettings>(*implementation->params);
        auto data_services = create_data_services(limits, implementation->instance, *implementation->bus_settings);
        if (!data_services) {
            return std::unexpected(data_services.error());
        }

        implementation->output = std::move(data_services->output);
        implementation->bus_manager = std::move(data_services->bus);
        implementation->rpc = std::make_unique<rpc::detail::RpcManager>(implementation->instance);
        auto logs = log::detail::Manager::create_growing(*implementation->channels, *implementation->output,
                                                 implementation->instance_name);
        if (logs) {
            implementation->logs = std::move(*logs);
        } else {
            std::cerr << "Log unavailable: " << error_to_string(logs.error()) << '\n';
        }
        implementation->host_executable = std::move(host_executable);
        auto directory = implementation->reserve_socket_directory();
        if (!directory) {
            return std::unexpected(directory.error());
        }
        // Construct the owner before launching; its destructor can roll back a failed thread start.
        auto manager = std::unique_ptr<ModuleManager>(new ModuleManager(std::move(implementation)));
        manager->impl_->worker = std::jthread([state = manager->impl_.get()](std::stop_token token) {
            state->monitor(token);
        });
        return manager;
    } catch (const std::system_error& error) {
        return std::unexpected(
            Error{ErrorCode::ThreadFailed, ErrorOperation::StartWorker, osal::native_error(error.code())});
    } catch (const std::bad_alloc&) {
        return std::unexpected(failure(ErrorCode::ResourceExhausted, ErrorOperation::Create));
    }
}

Result<detail::LockDescriptor> detail::ManagerAccess::create_lock(ModuleManager& manager) {
    {
        std::lock_guard lock(manager.impl_->mutex);
        if (manager.impl_->closing) {
            return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::AccessLock));
        }
    }
    // Admission linearizes above. In-flight creation may finish during shutdown;
    // the registry retains it until destruction, without blocking supervision.
    return manager.impl_->locks->create();
}

Result<void> detail::ManagerAccess::configure_params(ModuleManager& manager, std::filesystem::path data_root) {
    auto result = manager.impl_->params->configure(data_root / manager.impl_->instance_name / "params.toml");
    // Registration follows load even when file I/O failed: live settings remain
    // available. Module admission begins only after this startup stage returns.
    auto registered = manager.impl_->bus_settings->initialize();
    if (!registered) {
        return std::unexpected(registered.error());
    }

    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }
    return {};
}
Result<std::vector<std::string>> detail::ManagerAccess::configure_network_from_params(ModuleManager& manager) {
    auto arguments = prepare_network(manager, manager.impl_->instance_name, *manager.impl_->bus_manager);
    std::lock_guard lock(manager.impl_->mutex);
    if (!arguments) {
        manager.impl_->network_startup = NetworkStartup::Failed;
        return std::unexpected(arguments.error());
    }

    manager.impl_->network_startup = arguments->empty() ? NetworkStartup::Disabled : NetworkStartup::Enabled;
    return arguments;
}

detail::NetworkStartup detail::ManagerAccess::network_startup(const ModuleManager& manager) {
    std::lock_guard lock(manager.impl_->mutex);
    return manager.impl_->network_startup;
}

Result<std::string> detail::ManagerAccess::param_command(ModuleManager& manager, std::vector<std::string> args, std::stop_token cancellation) {
    if (args.size() == 3 && args[0] == "set") {
        auto validated = validate_network_edit(args[1], args[2]);
        if (!validated) {
            return std::unexpected(validated.error());
        }
    }

    const bool refresh_log = args.size() == 3 && args[0] == "set" &&
        (args[1] == "vinc.log_file_enabled" || args[1] == "vinc.log_file_bytes" ||
         args[1] == "vinc.log_total_bytes");
    auto result = manager.impl_->params->command(std::move(args), cancellation);
    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }

    if (refresh_log) {
        // All current central Shell/Tcl writers share this validation point.
        // A validated edit changes desired settings, never the active file sink.
        auto refreshed = manager.impl_->log_settings->refresh();
        if (!refreshed) {
            return std::unexpected(refreshed.error());
        }

        if (!refreshed->empty()) {
            *result += "\n" + *refreshed;
        }
    }

    return result;
}
Result<void> detail::ManagerAccess::register_param(ModuleManager& manager, std::string name, param::Value defaults,
                                                 param::RestartHint restart_hint) {
    auto result = manager.impl_->params->register_framework(std::move(name), std::move(defaults), restart_hint);
    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }
    return {};
}
Result<param::ParamMap> detail::ManagerAccess::read_params(ModuleManager& manager, std::vector<std::string> names) {
    auto result = manager.impl_->params->read_current(std::move(names));
    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }

    return result;
}
Result<void> detail::ManagerAccess::set_param(ModuleManager& manager, std::string name, param::Value value) {
    auto result = manager.impl_->params->set_framework(std::move(name), std::move(value));
    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }

    return {};
}
std::string detail::ManagerAccess::param_diagnostic(ModuleManager& manager, std::uint64_t& cursor) {
    return manager.impl_->params->diagnostic(cursor);
}
Result<param::Snapshot> detail::ManagerAccess::param_snapshot(ModuleManager& manager) {
    auto result = manager.impl_->params->inspect();
    if (!result) {
        return std::unexpected(wrap_error(ErrorCode::ParamFailed, ErrorOperation::AccessParam, result.error()));
    }
    return result;
}

Result<detail::ManagementService*> detail::ManagerAccess::enable_control(ModuleManager& manager, bool startup_script) {
    auto id = nonce();
    if (!id) {
        return std::unexpected(id.error());
    }

    auto& impl = *manager.impl_;
    std::lock_guard lock(impl.mutex);
    if (impl.management || impl.closing) {
        return std::unexpected(Error{ErrorCode::Busy, ErrorOperation::Start});
    }
    try {
        impl.management = std::make_unique<ManagementService>(manager, *impl.bus_manager, *impl.params,
            impl.instance_name, std::move(*id), startup_script, impl.created);
    } catch (const std::system_error&) {
        return std::unexpected(Error{ErrorCode::ResourcesUnavailable, ErrorOperation::Start});
    }
    return impl.management.get();
}

void detail::ManagerAccess::control_script(ModuleManager& manager, std::string state, std::optional<Error> error) {
    if (manager.impl_->management) {
        manager.impl_->management->script(std::move(state), error);
    }
}

bool detail::ManagerAccess::control_shutdown_requested(ModuleManager& manager) {
    return manager.impl_->management && manager.impl_->management->requested();
}

std::vector<detail::ManagerAccess::TypeInfo> detail::ManagerAccess::control_types(ModuleManager& manager) {
    std::lock_guard lock(manager.impl_->mutex);
    std::vector<TypeInfo> result;
    for (const auto& [name, entry] : manager.impl_->module_types) {
        result.push_back({name, entry.system.has_value(), entry.module.python.has_value()});
    }
    return result;
}

Result<param::Entry> detail::ManagerAccess::control_set(ModuleManager& manager, std::string name,
                                                       param::Value value, std::optional<Error>& apply_error) {
    apply_error.reset();
    auto valid = validate_network_edit(name, param::value_text(value));
    if (!valid) {
        return std::unexpected(valid.error());
    }
    auto result = manager.impl_->params->update(name, std::move(value));
    if (result && (name == "vinc.log_file_enabled" || name == "vinc.log_file_bytes" ||
                   name == "vinc.log_total_bytes")) {
        auto refreshed = manager.impl_->log_settings->refresh();
        if (!refreshed) {
            // The central write has committed. Do not report a second failure
            // as if the caller could safely submit that write again.
            apply_error = refreshed.error();
        }
    }
    return result;
}

ModuleManager::~ModuleManager() {
    {
        std::lock_guard registry_lock(impl_->mutex);
        impl_->closing = true;
    }

    if (impl_->management) {
        impl_->management->shutdown();
    }
    // Keep supervision running while every Module receives its stop grace period.
    auto deadline = Clock::now();
    impl_->visit_active([&](const auto& record) {
        std::lock_guard record_lock(record->mutex);
        request_user_stop(*record);
        deadline = (std::max)(deadline, Clock::now() + record->module_type.policy.stop_timeout +
                                            shutdown_observation_grace);
    });
    impl_->wake->notify();

    impl_->visit_active([&](const auto& record) {
        std::unique_lock record_lock(record->mutex);
        record->changed.wait_until(record_lock, deadline, [&] {
            return terminal(record->snapshot.state);
        });
    });

    impl_->worker.request_stop();
    impl_->wake->notify();
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }

    impl_->management.reset();
    // After the supervisor joins, this thread exclusively performs final cleanup.
    for (auto& [mid, record] : impl_->records) {
        std::lock_guard record_lock(record->mutex);
        if (record->process) {
            (void)record->process->terminate();
        }
        if (record->session) {
            record->session->close();
        }
        close_listener(*record);
    }
    // No provider call may outlive Param, including timed-out registration
    // requests still queued on the Bus worker. Supervision has already joined.
    impl_->bus_manager.reset();
    impl_->bus_settings.reset();
    impl_->log_settings.reset();
    impl_->params.reset();
    impl_->rpc.reset();

    // Normal destructor-driven stop also drains observed generations. The
    // bounded fallback does not pretend that unobserved process exits occurred.
    (void)impl_->output->wait_until(Clock::now() + output_drain_timeout);
    impl_->logs.reset();
    impl_->channels.reset();
    std::error_code remove_error;
    std::filesystem::remove(impl_->directory, remove_error);
}

output_hub::OutputHub& ModuleManager::output_hub() noexcept {
    return *impl_->output;
}

// ModuleType registration and Module startup.

Result<void> ModuleManager::register_module_type(ModuleType module_type) {
    return register_type(std::move(module_type), nullptr);
}

Result<void> detail::ManagerAccess::register_system_module(ModuleManager& manager, ModuleType type,
                                                          SystemModuleOptions options) {
    return manager.register_type(std::move(type), &options);
}

Result<void> ModuleManager::register_type(ModuleType module_type, const detail::SystemModuleOptions* system) {
    if (!valid_policy(module_type.policy)) {
        return std::unexpected(failure(ErrorCode::InvalidPolicy, ErrorOperation::RegisterType));
    }
    if (system && !valid_system_policy(*system)) {
        return std::unexpected(failure(ErrorCode::InvalidPolicy, ErrorOperation::RegisterType));
    }
    if (system && (system->name.size() > module_name_limit_bytes || !param::valid_segment(system->name) ||
                   system->name == "vinc" || system->name == "param" || system->name == module_type.name)) {
        return std::unexpected(failure(ErrorCode::InvalidName, ErrorOperation::RegisterType));
    }
    if (module_type.name.empty() || module_type.name.size() > module_name_limit_bytes ||
        module_type.name.find('\0') != std::string::npos ||
        (!module_type.python && !module_type.library.is_absolute())) {
        return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::RegisterType));
    }
    if (module_type.python) {
        const auto& python = *module_type.python;
        if (!module_type.library.empty() || !python.script.is_absolute() || !python.bootstrap.is_absolute() ||
            (!python.executable.empty() && !python.executable.is_absolute())) {
            return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::RegisterType));
        }
    }

    std::lock_guard registry_lock(impl_->mutex);
    if (impl_->closing) {
        return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::RegisterType));
    }
    if (impl_->reserved_commands.contains(module_type.name) || impl_->system_name(module_type.name)) {
        return std::unexpected(failure(ErrorCode::NameReserved, ErrorOperation::RegisterType));
    }
    if (impl_->module_types.contains(module_type.name) || impl_->programs.contains(module_type.name) ||
        impl_->find_locked(module_type.name)) {
        return std::unexpected(failure(ErrorCode::NameExists, ErrorOperation::RegisterType));
    }
    if (system && (impl_->system_name(system->name) || impl_->module_types.contains(system->name) ||
                   impl_->programs.contains(system->name) || impl_->find_locked(system->name))) {
        return std::unexpected(failure(ErrorCode::NameExists, ErrorOperation::RegisterType));
    }
    RegisteredType registered{std::move(module_type), std::nullopt};
    if (system) {
        registered.system = *system;
    }
    const auto type_name = registered.module.name;
    impl_->module_types.emplace(type_name, std::move(registered));
    return {};
}

Result<MID> ModuleManager::start_module(const std::string& name, std::vector<std::string> args,
                                       ModuleStartOptions options) {
    return start_type(name, std::move(args), options, false);
}

Result<MID> detail::ManagerAccess::start_system_module(ModuleManager& manager, const std::string& name,
                                                     std::vector<std::string> args) {
    return manager.start_type(name, std::move(args), {}, true);
}

Result<MID> ModuleManager::start_type(const std::string& name, std::vector<std::string> args,
                                    ModuleStartOptions options, bool system) {
    return detail::ManagerAccess::start(*this, name, std::move(args), options, system, {});
}

Result<MID> detail::ManagerAccess::start(ModuleManager& manager, const std::string& name,
                                         std::vector<std::string> args, ModuleStartOptions options,
                                         bool system, std::shared_ptr<StartTicket>* ticket) try {
    auto& impl_ = manager.impl_;
    auto encoded = control::encode_arguments(args);
    if (!encoded) {
        return std::unexpected(
            wrap_error(ErrorCode::InvalidArgument, ErrorOperation::Start, encoded.error()));
    }

    std::lock_guard registry_lock(impl_->mutex);
    if (impl_->closing) {
        return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::Start));
    }
    const auto entry = impl_->module_types.find(name);
    if (entry == impl_->module_types.end()) {
        return std::unexpected(failure(ErrorCode::ModuleTypeNotFound, ErrorOperation::Start));
    }
    if (entry->second.system.has_value() != system) {
        return std::unexpected(failure(ErrorCode::SystemModuleProtected, ErrorOperation::Start));
    }
    if (system) {
        // Keep one logical owner even while failed/stopped; only framework recovery
        // may replace its generation. Ordinary starts cannot reset its rate budget.
        if (impl_->names.contains(entry->second.system->name)) {
            return std::unexpected(failure(ErrorCode::SystemModuleProtected, ErrorOperation::Start));
        }
    }
    if (impl_->pending_starts >= pending_start_limit) {
        return std::unexpected(failure(ErrorCode::CapacityExceeded, ErrorOperation::Start));
    }
    auto mid = new_mid();
    if (!mid) {
        return std::unexpected(mid.error());
    }

    auto record = std::make_shared<Record>();
    record->module_type = entry->second.module;
    record->system = entry->second.system;
    if (record->system) {
        record->snapshot.kind = ModuleKind::System;
        record->snapshot.name = record->system->name;
        record->snapshot.system_enabled = record->system->enabled;
    }
    record->snapshot.mid = *mid;
    record->snapshot.generation = *mid;
    record->snapshot.module_type = name;
    record->snapshot.plugin_path = record->module_type.library;
    if (record->module_type.python) {
        record->snapshot.python_script = record->module_type.python->script;
    }
    record->snapshot.debug = options.debug;
    record->arguments = std::move(args);
    if (ticket) {
        record->ticket = std::make_shared<StartTicket>();
        record->ticket->receipt.mid = *mid;
        record->ticket->receipt.name.reserve(module_name_limit_bytes);
        record->ticket->deadline = Clock::now() + record->module_type.policy.startup_timeout + readiness_wait_grace;
    }

    impl_->records.emplace(*mid, record);
    if (system) {
        try {
            impl_->names.emplace(record->snapshot.name, record);
        } catch (const std::bad_alloc&) {
            impl_->records.erase(*mid);
            throw;
        }
    }
    if (ticket) {
        *ticket = record->ticket;
    }
    ++impl_->pending_starts;
    impl_->wake->notify();
    return *mid;
} catch (const std::bad_alloc&) {
    return std::unexpected(failure(ErrorCode::ResourceExhausted, ErrorOperation::Start));
}

Result<detail::ManagerAccess::ModuleKeyReceipt> detail::ManagerAccess::wait_for_start(
    const std::shared_ptr<StartTicket>& ticket, std::stop_token stop) {
    std::unique_lock lock(ticket->mutex);
    if (!ticket->changed.wait_until(lock, stop, ticket->deadline, [&] { return ticket->settled; })) {
        return std::unexpected(failure(stop.stop_requested() ? ErrorCode::Cancelled : ErrorCode::Timeout,
                                       ErrorOperation::WaitRunning));
    }
    if (ticket->error) {
        return std::unexpected(*ticket->error);
    }
    return ticket->receipt;
}

Result<detail::ManagerAccess::ModuleKeyReceipt> detail::ManagerAccess::start_and_wait(
    ModuleManager& manager, const std::string& name, std::vector<std::string> args, std::stop_token stop) {
    std::shared_ptr<StartTicket> ticket;
    auto mid = start(manager, name, std::move(args), {}, false, &ticket);
    if (!mid) {
        return std::unexpected(mid.error());
    }
    return wait_for_start(ticket, stop);
}

Result<void> ModuleManager::wait_debug_ready(MID mid, Deadline deadline, std::stop_token stop) {
    auto record = impl_->find(mid);
    if (!record) {
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::WaitDebugReady));
    }

    std::unique_lock lock(record->mutex);
    if (!record->snapshot.debug) {
        return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::WaitDebugReady));
    }

    while (!record->snapshot.debug_waiting && !record->fault && !record->user_stop &&
           !terminal(record->snapshot.state) && !record->debug_gate_seen &&
           !stop.stop_requested() && Clock::now() < deadline) {
        record->changed.wait_until(lock, (std::min)(deadline, Clock::now() + supervisor_poll_interval));
    }

    if (stop.stop_requested()) {
        return std::unexpected(failure(ErrorCode::Cancelled, ErrorOperation::WaitDebugReady));
    }

    if (record->fault && record->snapshot.last_failure) {
        return std::unexpected(record->snapshot.last_failure->error);
    }

    if (record->user_stop || terminal(record->snapshot.state)) {
        return std::unexpected(failure(ErrorCode::NotRunning, ErrorOperation::WaitDebugReady));
    }

    if (record->snapshot.debug_waiting) {
        return {};
    }

    return std::unexpected(failure(record->debug_gate_seen ? ErrorCode::InvalidArgument : ErrorCode::Timeout,
                                    ErrorOperation::WaitDebugReady));
}

Result<void> ModuleManager::continue_debug(MID mid) {
    auto record = impl_->find(mid);
    if (!record) {
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::ContinueDebug));
    }

    std::lock_guard lock(record->mutex);
    if (!record->snapshot.debug || !record->snapshot.debug_waiting) {
        return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::ContinueDebug));
    }

    if (record->user_stop || record->fault || record->snapshot.state != ModuleState::Starting) {
        return std::unexpected(failure(ErrorCode::NotRunning, ErrorOperation::ContinueDebug));
    }

    auto sent = record->session->send({control::Kind::Event, detail::lifecycle, detail::debug_continue});
    if (!sent) {
        return std::unexpected(wrap_error(ErrorCode::ChannelFailed, ErrorOperation::ContinueDebug, sent.error()));
    }

    record->snapshot.debug_waiting = false;
    record->changed.notify_all();
    return {};
}

namespace {
Result<void> startup_result(const Diagnostic& diagnostic, bool accept_completion) {
    const auto& snapshot = diagnostic.snapshot;
    if (snapshot.last_failure && snapshot.last_failure->mid == snapshot.mid) {
        return std::unexpected(snapshot.last_failure->error);
    }
    if (accept_completion && diagnostic.normal_completion) {
        return {};
    }
    return std::unexpected(failure(ErrorCode::NotRunning, ErrorOperation::WaitRunning));
}

Result<void> wait_for_record(const std::shared_ptr<Record>& record, const ModuleKey& key,
                             std::optional<Deadline> until, std::stop_token stop) {
    const auto deadline = until.value_or(Clock::now() + record->module_type.policy.startup_timeout +
                                        readiness_wait_grace);
    std::unique_lock record_lock(record->mutex);
    while (!record->user_stop && record->snapshot.state != ModuleState::Running &&
           !terminal(record->snapshot.state) && !record->startup_rejected && matches(*record, key) &&
           !(record->system && record->fault) &&
           !stop.stop_requested() && Clock::now() < deadline) {
        record->changed.wait_until(record_lock,
                                   (std::min)(deadline, Clock::now() + supervisor_poll_interval));
    }
    if (!matches(*record, key)) {
        return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::WaitRunning));
    }
    if (stop.stop_requested()) {
        return std::unexpected(failure(ErrorCode::Cancelled, ErrorOperation::WaitRunning));
    }
    if (record->snapshot.state == ModuleState::Running && !record->user_stop) {
        return {};
    }
    if (record->user_stop || terminal(record->snapshot.state) ||
        (record->snapshot.last_failure && record->snapshot.last_failure->mid == record->snapshot.mid)) {
        return startup_result(*record->diagnostic, !until);
    }
    return std::unexpected(failure(ErrorCode::Timeout, ErrorOperation::WaitRunning));
}
}

Result<void> ModuleManager::wait_running(const ModuleKey& key, Deadline deadline, std::stop_token stop) {
    Impl::HistoryEntry prior;
    if (auto record = impl_->find(key, &prior)) {
        return wait_for_record(record, key, deadline, stop);
    }
    if (!prior || stop.stop_requested()) {
        return std::unexpected(failure(prior ? ErrorCode::Cancelled : ErrorCode::ModuleNotFound,
                                       ErrorOperation::WaitRunning));
    }
    return startup_result(*prior, false);
}

Result<void> ModuleManager::wait_started(const ModuleKey& key, std::stop_token stop) {
    Impl::HistoryEntry prior;
    if (auto record = impl_->find(key, &prior)) {
        return wait_for_record(record, key, std::nullopt, stop);
    }
    if (!prior || stop.stop_requested()) {
        return std::unexpected(failure(prior ? ErrorCode::Cancelled : ErrorCode::ModuleNotFound,
                                       ErrorOperation::WaitRunning));
    }
    return startup_result(*prior, true);
}

Result<void> ModuleManager::reserve_command_name(const std::string& name) {
    std::lock_guard registry_lock(impl_->mutex);
    if (name.empty()) {
        return std::unexpected(failure(ErrorCode::InvalidName, ErrorOperation::ReserveName));
    }
    if (impl_->closing) {
        return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::ReserveName));
    }
    if (impl_->module_types.contains(name) || impl_->programs.contains(name) || impl_->find_locked(name)) {
        return std::unexpected(failure(ErrorCode::NameExists, ErrorOperation::ReserveName));
    }
    impl_->reserved_commands.insert(name);
    return {};
}

void ModuleManager::begin_shutdown() {
    if (impl_->management) {
        impl_->management->shutdown();
    }
    // Hold admission lock until every existing record has been marked: no start can slip through.
    std::lock_guard registry_lock(impl_->mutex);
    impl_->closing = true;
    for (auto& [mid, record] : impl_->records) {
        std::lock_guard record_lock(record->mutex);
        request_user_stop(*record);
        record->changed.notify_all();
    }
    impl_->wake->notify();
}

std::vector<ModuleSnapshot> ModuleManager::snapshots(bool include_history) const {
    std::vector<ModuleSnapshot> result;
    impl_->read_page(0, (std::numeric_limits<std::size_t>::max)(), include_history,
                     [&](const Diagnostic& item) {
        if (include_history || !terminal(item.snapshot.state)) {
            result.push_back(item.snapshot);
        }
    });
    return result;
}

MID detail::ManagerAccess::last_mid(ModuleManager& manager) {
    const auto& impl = *manager.impl_;
    std::lock_guard lock(impl.mutex);
    const MID active = impl.records.empty() ? 0 : impl.records.rbegin()->first;
    const MID past = impl.history.empty() ? 0 : impl.history.back()->snapshot.mid;
    return (std::max)(active, past);
}

detail::ManagerAccess::Counts detail::ManagerAccess::counts(ModuleManager& manager) {
    Counts result;
    auto& impl = *manager.impl_;
    std::lock_guard lock(impl.mutex);
    result.total = impl.records.size() + impl.history.size();
    for (const auto& [mid, record] : impl.records) {
        std::lock_guard record_lock(record->mutex);
        if (record->snapshot.state == ModuleState::Running) {
            ++result.running;
        }
    }
    return result;
}

std::vector<detail::ManagerAccess::ControlSnapshot> detail::ManagerAccess::control_page(
    ModuleManager& manager, MID after, std::size_t limit) {
    std::vector<ControlSnapshot> result;
    manager.impl_->read_page(after, limit, true, [&](const Diagnostic& item) {
        result.push_back(item.control_snapshot());
    });
    return result;
}

// Finish means both OS exit observation and BusManager cleanup have completed.
// A caller deadline only ends this wait; the supervisor continues stopping children.
Result<void> ModuleManager::wait_shutdown(vinc::Deadline deadline) {
    begin_shutdown();
    bool complete = true;
    impl_->visit_active([&](const auto& record) {
        if (!complete) {
            return;
        }
        std::unique_lock lock(record->mutex);
        complete = record->changed.wait_until(lock, deadline, [&] {
            return terminal(record->snapshot.state) && !record->process;
        });
    });
    if (!complete) {
        return std::unexpected(failure(ErrorCode::Timeout, ErrorOperation::WaitShutdown));
    }

    auto bus = impl_->bus_manager->drain_until(deadline);
    if (!bus) {
        return std::unexpected(wrap_error(ErrorCode::BusFailed, ErrorOperation::WaitShutdown, bus.error()));
    }
    auto output = impl_->output->wait_until(deadline);
    if (!output) {
        return std::unexpected(
            wrap_error(ErrorCode::OutputFailed, ErrorOperation::WaitShutdown, output.error()));
    }

    return {};
}

Result<void> ModuleManager::stop_module(const ModuleKey& key, vinc::Deadline deadline) {
    return detail::ManagerAccess::stop(*this, key, deadline, nullptr);
}

Result<void> detail::ManagerAccess::stop(ModuleManager& manager, const ModuleKey& key, Deadline deadline,
                                         ControlSnapshot* evidence, std::shared_ptr<const ModuleEvidence> pin) {
    ModuleManager::Impl::HistoryEntry prior;
    MID target{};
    auto record = manager.impl_->find(key, &prior, &target);
    if (!record && !prior && pin) {
        // An accepted stop can wait behind a slow stop. A rekey changes MID
        // under the registry lock. A retired MID's final evidence is immutable.
        std::lock_guard lock(manager.impl_->mutex);
        const auto* requested = std::get_if<MID>(&key);
        if (!requested || *requested != pin->snapshot.mid) {
            return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::Stop));
        }
        prior = std::move(pin);
    }
    if (prior) {
        if (evidence) {
            *evidence = prior->control_snapshot();
        }
        return {};
    }
    if (!record) {
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::Stop));
    }

    std::unique_lock record_lock(record->mutex);
    if (record->snapshot.mid != target) {
        return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::Stop));
    }
    if (record->system) {
        return std::unexpected(failure(ErrorCode::SystemModuleProtected, ErrorOperation::Stop));
    }

    request_user_stop(*record);
    manager.impl_->wake->notify();

    if (!record->changed.wait_until(record_lock, deadline, [&] {
            return terminal(record->snapshot.state);
        })) {
        return std::unexpected(failure(ErrorCode::Timeout, ErrorOperation::Stop));
    }
    if (evidence) {
        // A same-name successor can retire the record as soon as we unlock.
        *evidence = record->control_snapshot();
    }
    return {};
}

Result<void> ModuleManager::forget_module(const ModuleKey& key) {
    std::lock_guard registry_lock(impl_->mutex);
    auto record = impl_->find_locked(key);
    if (!record) {
        if (auto item = impl_->history_locked(key)) {
            impl_->erase_history(item);
            return {};
        }
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::Forget));
    }

    std::lock_guard record_lock(record->mutex);
    if (!matches(*record, key)) {
        return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::Forget));
    }
    if (record->system) {
        return std::unexpected(failure(ErrorCode::SystemModuleProtected, ErrorOperation::Forget));
    }

    if (!terminal(record->snapshot.state) || record->process) {
        return std::unexpected(failure(ErrorCode::Busy, ErrorOperation::Forget));
    }

    impl_->release_locked(*record);
    return {};
}

std::optional<ModuleSnapshot> ModuleManager::inspect(const ModuleKey& key) const {
    return impl_->inspect(key);
}

std::optional<ModuleSnapshot> detail::ManagerAccess::pin_stop(
    ModuleManager& manager, MID mid, std::shared_ptr<const ModuleEvidence>& pin) {
    return manager.impl_->inspect(mid, &pin);
}

// Read Ready metadata under the generation lock without dispatching a hook.
Result<CommandCatalog> ModuleManager::describe_commands(MID mid) const {
    auto record = impl_->find(mid);
    if (!record) {
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::Command));
    }

    std::lock_guard record_lock(record->mutex);
    if (!matches(*record, mid)) {
        return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::Command));
    }

    return record->command_catalog;
}

// Commands and completion requests execute inside the Module process.

namespace {
// Both ordinary commands and framework service toggles use the same wire result.
Result<CommandReply> command_result(Result<control::Frame> response) {
    if (!response) {
        return std::unexpected(response.error());
    }
    auto body = detail::decode_response(response->payload);
    if (!body) {
        if (body.error().is(ErrorCode::Protocol)) {
            return std::unexpected(wrap_error(ErrorCode::ReplyOutcomeUnknown, ErrorOperation::Command,
                                              body.error()));
        }

        return std::unexpected(body.error());
    }
    auto reply = detail::decode_command_reply(*body);
    if (!reply) {
        return std::unexpected(wrap_error(ErrorCode::ReplyOutcomeUnknown, ErrorOperation::Command, reply.error()));
    }
    return reply;
}
}

Result<CommandReply> ModuleManager::command(const ModuleKey& key, std::vector<std::string> args, Deadline deadline,
                                       std::stop_token stop) {
    return command_result(impl_->request(key, detail::execute, std::move(args), deadline, stop));
}

Result<void> detail::ManagerAccess::set_system_enabled(ModuleManager& manager, const ModuleKey& key,
                                                       bool enabled, Deadline deadline, std::stop_token cancellation) {
    if (cancellation.stop_requested()) {
        return std::unexpected(failure(ErrorCode::Cancelled, ErrorOperation::Command));
    }

    MID target{};
    auto record = manager.impl_->find(key, nullptr, &target);
    if (!record) {
        return std::unexpected(failure(ErrorCode::ModuleNotFound, ErrorOperation::Command));
    }

    MID mid;
    {
        std::lock_guard lock(record->mutex);
        if (record->snapshot.mid != target) {
            return std::unexpected(failure(ErrorCode::GenerationChanged, ErrorOperation::Command));
        }
        if (!record->system || !record->snapshot.system_enabled) {
            return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::Command));
        }

        if (record->user_stop) {
            return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::Command));
        }

        if (Clock::now() >= deadline) {
            return std::unexpected(failure(ErrorCode::Timeout, ErrorOperation::Command));
        }

        const auto state = record->snapshot.state;
        if (state == ModuleState::Queued || state == ModuleState::RestartWaiting || state == ModuleState::Stopping) {
            record->snapshot.system_enabled = enabled;
            return {};
        }

        if (state == ModuleState::Starting) {
            return std::unexpected(failure(ErrorCode::Busy, ErrorOperation::Command));
        }

        mid = record->snapshot.mid;
    }

    // Pin this attempt to its MID. A restart between inspection and enqueue must
    // reject the request, rather than apply an old command to a replacement.
    auto result = command_result(manager.impl_->request(mid, detail::execute,
        {enabled ? "enable" : "disable"}, deadline, cancellation, enabled));
    if (!result) {
        return std::unexpected(result.error());
    }

    if (result->return_code != 0) {
        return std::unexpected(failure(ErrorCode::HookFailed, ErrorOperation::Command));
    }

    return {};
}

Result<std::vector<std::string>> ModuleManager::complete(const ModuleKey& key, std::vector<std::string> args,
                                                         Deadline deadline) {
    auto response = impl_->request(key, detail::complete, std::move(args), deadline);
    if (!response) {
        return std::unexpected(response.error());
    }
    auto body = detail::decode_response(response->payload);
    if (!body) {
        return std::unexpected(body.error());
    }
    auto decoded = control::decode_arguments(*body);
    if (!decoded) {
        return std::unexpected(wrap_error(ErrorCode::Protocol, ErrorOperation::Complete, decoded.error()));
    }
    return std::move(*decoded);
}

Result<void> ModuleManager::unregister_module_type(const std::string& name) {
    std::lock_guard registry_lock(impl_->mutex);
    const auto entry = impl_->module_types.find(name);
    if (entry != impl_->module_types.end() && entry->second.system) {
        return std::unexpected(failure(ErrorCode::SystemModuleProtected, ErrorOperation::UnregisterType));
    }
    if (!impl_->module_types.erase(name)) {
        return std::unexpected(failure(ErrorCode::ModuleTypeNotFound, ErrorOperation::UnregisterType));
    }
    return {};
}

Result<int32_t> ModuleManager::call_module_type_interface(const std::string& name,
                                                          std::vector<std::string> args) {
    auto started = detail::ManagerAccess::start_and_wait(*this, name, std::move(args));
    if (!started) {
        return std::unexpected(started.error());
    }
    return 0;
}

Result<CommandReply> ModuleManager::call_module_interface(const std::string& name, std::vector<std::string> args) {
    return command(name, std::move(args), Clock::now() + adapter_command_timeout);
}

Result<std::vector<std::string>> ModuleManager::call_module_type_autoComplete(const std::string& name,
                                                                              std::vector<std::string>) {
    if (!has_module_type(name)) {
        return std::unexpected(failure(ErrorCode::ModuleTypeNotFound, ErrorOperation::Complete));
    }
    return {};
}

Result<std::vector<std::string>> ModuleManager::call_module_autoComplete(const std::string& name,
                                                                         std::vector<std::string> args) {
    return complete(name, std::move(args), Clock::now() + adapter_completion_timeout);
}

Result<void> ModuleManager::register_micro_program(const std::string& name, CommandFunction main,
                                                   AutoCompleteFunction completion) {
    std::lock_guard registry_lock(impl_->mutex);
    if (name.empty() || !main) {
        return std::unexpected(failure(ErrorCode::InvalidArgument, ErrorOperation::RegisterMicroProgram));
    }
    if (impl_->closing) {
        return std::unexpected(failure(ErrorCode::Closing, ErrorOperation::RegisterMicroProgram));
    }
    if (impl_->reserved_commands.contains(name) || impl_->system_name(name)) {
        return std::unexpected(failure(ErrorCode::NameReserved, ErrorOperation::RegisterMicroProgram));
    }
    if (impl_->programs.contains(name) || impl_->module_types.contains(name) || impl_->find_locked(name)) {
        return std::unexpected(failure(ErrorCode::NameExists, ErrorOperation::RegisterMicroProgram));
    }
    impl_->programs.emplace(name, microProgram{name, std::move(main), std::move(completion)});
    return {};
}

Result<int32_t> ModuleManager::call_micro_program(const std::string& name, std::vector<std::string> args) {
    CommandFunction function;
    {
        std::lock_guard registry_lock(impl_->mutex);
        const auto program = impl_->programs.find(name);
        if (program == impl_->programs.end()) {
            return std::unexpected(failure(ErrorCode::MicroProgramNotFound, ErrorOperation::MicroProgram));
        }
        function = program->second.main_func;
    }
    try {
        auto result = function(args);
        if (!result) {
            return std::unexpected(
                wrap_error(ErrorCode::HookFailed, ErrorOperation::MicroProgram, result.error()));
        }
        return *result;
    } catch (...) {
        return std::unexpected(failure(ErrorCode::HookException, ErrorOperation::MicroProgram));
    }
}

Result<std::vector<std::string>>
ModuleManager::call_micro_program_autoComplete(const std::string& name, std::vector<std::string> args) {
    AutoCompleteFunction function;
    {
        std::lock_guard registry_lock(impl_->mutex);
        const auto program = impl_->programs.find(name);
        if (program == impl_->programs.end()) {
            return std::unexpected(
                failure(ErrorCode::MicroProgramNotFound, ErrorOperation::MicroProgramComplete));
        }
        function = program->second.autoComplete_func;
    }
    if (!function) {
        return {};
    }
    try {
        auto result = function(args);
        if (!result) {
            return std::unexpected(
                wrap_error(ErrorCode::HookFailed, ErrorOperation::MicroProgramComplete, result.error()));
        }
        return std::move(*result);
    } catch (...) {
        return std::unexpected(failure(ErrorCode::HookException, ErrorOperation::MicroProgramComplete));
    }
}

// Registry queries return copies, so callers do not retain internal locks or references.

std::vector<std::string> ModuleManager::get_registered_module_type_names(bool include_system) const {
    std::lock_guard registry_lock(impl_->mutex);
    std::vector<std::string> names;
    for (const auto& [name, type] : impl_->module_types) {
        if (include_system || !type.system) {
            names.push_back(name);
        }
    }
    return names;
}

std::vector<std::string> ModuleManager::get_active_module_names(bool include_system) const {
    std::vector<std::string> names;
    impl_->visit_active([&](const auto& record) {
        std::lock_guard record_lock(record->mutex);
        if ((include_system || !record->system) && !record->snapshot.name.empty() && !terminal(record->snapshot.state)) {
            names.push_back(record->snapshot.name);
        }
    });
    return names;
}

std::vector<std::string> ModuleManager::get_micro_program_names() const {
    std::lock_guard registry_lock(impl_->mutex);
    std::vector<std::string> names;
    for (const auto& [name, _] : impl_->programs) {
        names.push_back(name);
    }
    return names;
}

bool ModuleManager::has_module_type(const std::string& name) const {
    std::lock_guard registry_lock(impl_->mutex);
    return impl_->module_types.contains(name);
}

bool ModuleManager::has_active_module(const std::string& name) const {
    const auto snapshot = inspect(name);
    return snapshot && !terminal(snapshot->state);
}

bool ModuleManager::has_micro_program(const std::string& name) const {
    std::lock_guard registry_lock(impl_->mutex);
    return impl_->programs.contains(name);
}
} // namespace vinc

namespace vinc::detail {
Result<log::FileOptions> ManagerAccess::configure_log_from_params(ModuleManager& manager,
                                                               std::filesystem::path root) {
    auto selected = manager.impl_->log_settings->read();
    if (!selected) {
        if (manager.impl_->logs) {
            auto unavailable = manager.impl_->logs->configuration_unavailable(selected.error());
            if (!unavailable) {
                return std::unexpected(wrap_error(module_system::ErrorCode::LogFailed,
                    module_system::ErrorOperation::AccessLog, unavailable.error()));
            }
        }

        return std::unexpected(wrap_error(module_system::ErrorCode::LogFailed,
            module_system::ErrorOperation::AccessLog, selected.error()));
    }

    auto configured = configure_log(manager, std::move(root), selected->files);
    if (!selected->correction.empty()) {
        // File output may intentionally be disabled or unavailable. Always make
        // startup repair visible without making diagnostic delivery a prerequisite.
        std::cerr << selected->correction << '\n';
        if (manager.impl_->logs) {
            manager.impl_->logs->diagnostic(selected->correction);
        }
    }

    if (!configured) {
        return std::unexpected(configured.error());
    }

    return selected->files;
}

Result<void> ManagerAccess::configure_log(ModuleManager& manager, std::filesystem::path root,
                                          log::FileOptions options) {
    if (!manager.impl_->logs) {
        return std::unexpected(Error{module_system::ErrorCode::LogFailed, module_system::ErrorOperation::AccessLog});
    }
    auto result = manager.impl_->logs->configure(root / manager.impl_->instance_name / "logs", options);
    if (!result) {
        return std::unexpected(wrap_error(module_system::ErrorCode::LogFailed, module_system::ErrorOperation::AccessLog, result.error()));
    }
    return {};
}

Result<std::string> ManagerAccess::log_command(ModuleManager& manager, const std::vector<std::string>& args) {
    if (!manager.impl_->logs) {
        return std::unexpected(Error{module_system::ErrorCode::LogFailed, module_system::ErrorOperation::AccessLog});
    }
    auto result = manager.impl_->logs->command(args);
    if (!result) {
        return std::unexpected(wrap_error(module_system::ErrorCode::LogFailed, module_system::ErrorOperation::AccessLog, result.error()));
    }
    return result;
}

Result<void> ManagerAccess::log_diagnostic(ModuleManager& manager, std::string text) {
    if (!manager.impl_->logs) {
        return std::unexpected(Error{module_system::ErrorCode::LogFailed, module_system::ErrorOperation::AccessLog});
    }

    manager.impl_->logs->diagnostic(std::move(text), log::Level::Error);
    return {};
}

std::string ManagerAccess::log_take(ModuleManager& manager, log::View& view) {
    if (!manager.impl_->logs) {
        return {};
    }
    return manager.impl_->logs->take(view);
}

std::string ManagerAccess::log_notification(ModuleManager& manager, std::uint64_t& cursor) {
    if (!manager.impl_->logs) {
        return {};
    }
    return manager.impl_->logs->notification(cursor);
}
}
