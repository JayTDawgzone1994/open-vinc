#pragma once

// Framework integration contract: central supervision reports only confirmed exits.
// RingBuffer layout and reclamation stay owned by Message Bus; callers never modify its storage.
#include <vinc/time.hpp>
#include <vinc/detail/resource_names.hpp>
#include <vinc/message_bus/detail/runtime.hpp>
#include <vinc/message_bus/detail/registration_cleanup.hpp>
#include <functional>
#include <optional>

namespace vinc::message_bus::detail {
struct PublisherDefaults {
    std::uint32_t slots = config::message_bus_default_slots;
    std::uint64_t max_message_bytes = config::message_bus_default_message_bytes;
};

// Validate representable dimensions only, independent of aggregate admission.
Result<void> validate_publisher_defaults(PublisherDefaults, const Limits&);

// Serialized-worker admission: zero disables only the quota, never accounting
// overflow. A zero-cost operation is allowed even after the quota is lowered.
Result<void> check_shared_budget(std::uint64_t used, std::uint64_t additional,
    std::uint64_t maximum, ErrorOperation);

// Called only by the Bus worker for omitted options. The owner must keep the
// source alive until BusManager destruction has drained and joined that worker.
using PublisherDefaultsSource = std::function<Result<PublisherDefaults>()>;
// Queried on the same worker only when a distinct Topic would be created.
using TopicLimitSource = std::function<Result<std::uint32_t>()>;
using SharedBudgetSource = std::function<Result<std::uint64_t>()>;

struct TopologyStatus {
    std::uint64_t applied = 0;
    std::uint64_t target = 0;
    Deadline last_progress{};
};

// Allocation is a registration property. Active rings alone cannot distinguish
// a Lazy Publisher with readers from an Eager Publisher.
struct PublisherDescription {
    PublisherDiagnostics publisher;
    Allocation allocation;
};

struct TopicDescription {
    std::string name;
    std::uint64_t schema = 0;
    std::vector<PublisherDescription> publishers;
    std::vector<SubscriberInfo> subscribers;
    std::string next;
};

// Central reads can seek a name range without changing the Host query protocol.
enum class TopicMatch { Contains, Prefix };

class BusManager {
    struct Impl;
    std::unique_ptr<Impl> impl_;
    explicit BusManager(std::unique_ptr<Impl>) noexcept;

public:
    static vinc::Result<std::unique_ptr<BusManager>> create(Limits = {},
        std::shared_ptr<vinc::detail::ResourceNames> resources = {}, PublisherDefaultsSource defaults = {},
        TopicLimitSource topic_limit = {}, SharedBudgetSource shared_budget = {});
    ~BusManager();
    // Set once by central before admitting any Module. No call means disabled.
    Result<void> configure_network(std::string local_name);
    // Bounded central diagnostic, retained across subsequent successful registrations.
    std::optional<RegistrationCleanupFailure> last_registration_cleanup_failure() const;
    std::optional<TopologyStatus> topology_status(std::uint64_t owner) const;
    // Central diagnostics only. Call from a management worker, never from the
    // supervisor or Bus worker. Each read waits at most until the caller's deadline.
    Result<TopicPage> query_topics(TopicQuery, Deadline, TopicMatch = TopicMatch::Contains);
    Result<std::optional<TopicDescription>> describe_topic(std::string name, std::string cursor, Deadline);
    Result<std::optional<TopicDiagnostics>> inspect_topic(std::string name, Deadline);
    // Enqueue only; allocation/mapping runs on the BusManager worker, never supervisor.
    vinc::Result<void> submit(std::uint64_t owner, std::string name, std::shared_ptr<control::Session>,
                              control::Frame, std::string notification_name = {}, bool network_service = false);
    void exited(std::uint64_t owner);               // ONLY after Process::try_wait confirms exit
    vinc::Result<void> drain_until(vinc::Deadline); // call after all producer processes have exited
};
} // namespace vinc::message_bus::detail
