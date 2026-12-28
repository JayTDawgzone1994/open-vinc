#pragma once

#include <vinc/detail/runtime_services.hpp>
#include <vinc/module/contract_report.hpp>
#include <vinc/module/health.hpp>
#include <vinc/module/mid.hpp>
#include <vinc/osal/shared_memory.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace vinc::detail {
class ResourceNames;
inline constexpr int contract_exit_status = 76;

enum class ContractReportState { Empty, Writing, Committed };

// One mapping per generation. Fatal payload is read only after exit. Health
// has separate atomic slots and can also be sampled while the child lives.
class ContractReportStorage {
public:
    ~ContractReportStorage();
    static Result<std::unique_ptr<ContractReportStorage>> create(std::string name, MID mid);
    // Success transfers retirement to the central exit path. On failure only
    // a confirmed clean attempt releases the reservation. Cleanup is secondary.
    static Result<std::unique_ptr<ContractReportStorage>> create_reserved(
        ResourceNames& resources, MID mid, std::optional<Error>& cleanup);
    static Result<std::unique_ptr<ContractReportStorage>> open(std::string name, MID mid);
    Result<std::optional<ModuleContractReport>> read_after_exit() const noexcept;
    Result<ContractReportState> observe_state() const noexcept;
    Result<void> publish_health(Health level, std::string_view reason);
    HealthReport health() const noexcept;
    Result<void> close() noexcept;
    const std::string& name() const noexcept;
    [[noreturn]] void report_and_exit(const ContractViolation& violation) noexcept;

private:
    ContractReportStorage(std::string name, MID mid);
    Result<void> initialize(std::optional<Error>& cleanup);
    Result<void> map();
    std::string name_;
    MID mid_;
    bool owns_name_ = false;
    std::mutex health_writer_;
    osal::SharedMemory memory_;
    osal::SharedMemoryMapping mapping_;
    std::span<std::byte> bytes_;
};

}
