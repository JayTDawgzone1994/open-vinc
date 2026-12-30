#pragma once

// Typed cross-process publication for Ribosome-generated messages.
// Socket handles registration/topology; each Publisher owns a shared-memory ring buffer for payloads.

#include <vinc/message/generated.hpp>
#include <vinc/config.hpp>
#include <vinc/time.hpp>
#include <vinc/message_bus/error.hpp>
#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vinc::message_bus {

// One central registration per row, including callback-free subscriptions.
struct SubscriberInfo {
    std::uint64_t mid;
    std::string module_name;
    std::uint64_t subscription_id;
};

enum class Allocation { Eager, Lazy };
enum class PublishStatus { Published, NoSubscribers, NotReady, ReaderTimeout };

// max_message_bytes is the complete encoded size of one message, including layout
// metadata/alignment. Each Publisher gets its own ring buffer; a requested one slot becomes two.
struct PublisherOptions {
    // Resolve omitted fields when registering, not when constructing this object.
    // Explicit zero remains invalid; it is not a request for a default.
    std::optional<std::uint32_t> slots = std::nullopt;
    std::optional<std::uint64_t> max_message_bytes = std::nullopt;
    Allocation allocation = Allocation::Eager;
    // Applies only to protecting an existing reader on the next slot. Zero
    // tries once, an omitted timeout allows indefinite waiting.
    std::optional<std::chrono::milliseconds> reader_wait_timeout = std::nullopt;
};
// OldestRetained permits existing data; NewOnly starts each attached source cursor
// at its current head. get_last() is independent of this callback cursor.
enum class StartPosition {
    OldestRetained,
    NewOnly
};

struct SubscriberOptions {
    StartPosition start = StartPosition::OldestRetained;
    // Zero preserves unrestricted reception. Oversized callback records are skipped
    // before allocation and counted; get_last reports CapacityExceeded instead.
    std::uint64_t max_message_bytes = 0;
};

struct TopicInfo {
    std::string name;
    std::uint64_t schema = 0;
    std::uint32_t publishers = 0;
};

// Pages are individually consistent, not a transaction across changing topology.
struct TopicPage {
    std::vector<TopicInfo> topics;
    std::string next;
};

// Visibility counts registrations, never publication rate or ring allocation.
// Subscribed includes readers waiting for a writer. InUse requires both roles.
enum class TopicVisibility : std::uint8_t {
    All = 0,
    Subscribed = 1,
    InUse = 2
};

// Name search is case-sensitive substring matching; schema zero means any type.
// Opaque cursors bind visibility, search, schema and central generation. Empty pages may
// have a continuation: scan work is bounded even when nothing matches.
struct TopicQuery {
    std::string search;
    std::uint64_t schema = 0;
    std::string cursor;
    TopicVisibility visibility = TopicVisibility::All;
};

// Compact counters for paged monitoring. Compare rates only for the same
// Publisher ID and nonzero ring_epoch. Zero means registered but idle.
// Use inspect_topic() for ownership, ring sizes and wait history.
struct PublisherSummary {
    std::uint64_t id = 0;
    std::uint64_t published = 0;
    std::uint64_t collisions = 0;
    std::uint64_t current_wait_ns = 0;
    std::uint64_t ring_epoch = 0;
};

struct TopicSummary {
    std::string name;
    std::uint64_t schema = 0;
    std::uint32_t subscribers = 0;
    std::uint64_t lost_messages = 0;
    std::uint64_t oversized_messages = 0;
    std::vector<PublisherSummary> publishers;
};

// Only empty next ends the scan. Row size and reader work may shorten a page.
struct TopicSummaryPage {
    std::vector<TopicSummary> topics;
    std::string next;
};

struct Limits {
    // Initial per-App Param value, or the fixed standalone limit. Zero disables the count check.
    std::uint32_t max_topics = config::message_bus_default_topics;
    std::uint32_t publishers_per_topic = config::message_bus_default_publishers_per_topic;
    std::uint32_t subscribers_per_topic = config::message_bus_default_subscribers_per_topic;
    // Active Bus controls, payloads and Topic counters; 0 disables only this aggregate quota.
    std::uint64_t max_shared_bytes = config::message_bus_default_shared_bytes;
};

// Count one collision per reservation that encounters a reader, even with
// zero wait. Timeouts count unpublished attempts in this ring generation.
struct PublisherStats {
    std::uint32_t requested_slots = 0;
    std::uint32_t effective_slots = 0;
    std::uint64_t max_message_bytes = 0;
    std::uint64_t shared_bytes = 0;
    std::uint64_t published = 0;
    std::uint64_t collisions = 0;
    std::uint64_t total_wait_ns = 0;
    std::uint64_t longest_wait_ns = 0;
    std::uint64_t current_wait_ns = 0;
    std::uint64_t reader_timeouts = 0;
};

struct PublisherLoss {
    std::uint64_t publisher = 0;
    std::uint64_t overwrite_events = 0;
    std::uint64_t lost_messages = 0;
};

// Totals retain losses from retired sources without retaining unbounded source history.
struct SubscriberStats {
    std::uint64_t oversized_messages = 0;
    std::uint64_t overwrite_events = 0;
    std::uint64_t lost_messages = 0;
    std::vector<PublisherLoss> sources; // Only currently attached sources; totals include retired ones.
};

// Read-only, bounded control-plane diagnostics. Counters are independently sampled,
// not a transaction across publishers or readers. IDs distinguish publisher restarts.
struct PublisherDiagnostics {
    std::uint64_t id = 0;
    std::uint64_t owner = 0;
    std::string name;
    PublisherStats stats;
    std::uint64_t ring_epoch = 0;
};

struct TopicDiagnostics {
    std::string name;
    std::uint64_t schema = 0;
    std::uint32_t subscribers = 0;
    std::uint64_t lost_messages = 0;
    std::uint64_t overwrite_events = 0;
    std::uint64_t oversized_messages = 0;
    std::vector<PublisherDiagnostics> publishers;
};

struct TopicDiagnosticsPage {
    std::vector<TopicDiagnostics> topics;
    std::string next;
};

enum class ConnectionRole : std::uint32_t {
    Publisher = 1,
    Subscriber = 2
};

// Exclusive lexicographic cursor: topic, role, registration ID. An empty topic
// starts a scan. Set visibility on that first cursor and reuse next unchanged.
// Pages observe a changing registry, not an atomic global snapshot.
struct ConnectionCursor {
    std::string topic;
    ConnectionRole role = ConnectionRole::Publisher;
    std::uint64_t id = 0;
    TopicVisibility visibility = TopicVisibility::All;
    bool operator==(const ConnectionCursor&) const = default;
};

struct TopicConnection {
    ConnectionCursor key;
    std::uint64_t schema = 0;
    std::uint64_t mid = 0;
    // Subscribers have no writer ring. For Publishers zero denotes idle.
    std::uint64_t ring_epoch = 0;
};

struct TopicConnectionsPage {
    std::vector<TopicConnection> connections;
    ConnectionCursor next;
};

namespace detail {
struct PublisherCore;
struct SubscriberCore;
class ImageAccess;
struct LoanCore;
class RuntimeAccess;
class DispatchAccess;

struct LoanBinding {
    std::shared_ptr<LoanCore> loan;
    message::detail::Binding binding;
    std::optional<PublishStatus> skip_reason = std::nullopt;
};

vinc::Result<LoanBinding> borrow(const std::shared_ptr<PublisherCore>&, const message::detail::Schema&);
void construction_failed(const std::shared_ptr<PublisherCore>&, const std::shared_ptr<LoanCore>&) noexcept;
void abandon(const std::shared_ptr<LoanCore>&) noexcept;
bool usable(const std::shared_ptr<LoanCore>&) noexcept;
vinc::Result<void> commit(const std::shared_ptr<PublisherCore>&, const std::shared_ptr<LoanCore>&,
                    message::detail::Binding);
vinc::Result<PublishStatus> push(const std::shared_ptr<PublisherCore>&, message::detail::Binding);
void retire(const std::shared_ptr<PublisherCore>&) noexcept;
vinc::Result<void> close_confirmed(const std::shared_ptr<PublisherCore>&);
void retire(const std::shared_ptr<SubscriberCore>&) noexcept;
vinc::Result<void> close_confirmed(const std::shared_ptr<SubscriberCore>&);
vinc::Result<void> close_loaned(std::shared_ptr<SubscriberCore>&);
std::uint32_t subscriber_count(const std::shared_ptr<PublisherCore>&) noexcept;
PublisherStats stats(const std::shared_ptr<PublisherCore>&);
SubscriberStats stats(const std::shared_ptr<SubscriberCore>&);
using Factory = std::unique_ptr<BaseMessage> (*)(message::detail::Binding);
class RingBuffer;
struct ReadLease {
    ReadLease() = default;
    ReadLease(const ReadLease&) = delete;
    ReadLease& operator=(const ReadLease&) = delete;
    ~ReadLease();
    void finish() noexcept;

    std::shared_ptr<SubscriberCore> subscriber;
    std::shared_ptr<RingBuffer> ring;
    std::uint32_t reader = 0;
    message::detail::Access access;
    std::string topic;
    std::string publisher;
    std::uint64_t instance = 0;
    std::uint64_t timestamp = 0;
    std::uint64_t monotonic_timestamp = 0;
    std::uint64_t count = 0;
};
vinc::Result<std::unique_ptr<BaseMessage>> copy_read_loan(const ReadLease&, message::detail::Type, Factory);
vinc::Result<std::unique_ptr<BaseMessage>> read(const std::shared_ptr<SubscriberCore>&, bool latest,
                                          const message::detail::Schema&, Factory);
}
template <class T>
concept Message = std::is_base_of_v<message::GeneratedMessage<T>, T>;
template <Message T> class Publisher;
template <Message T> class Subscriber;
template <Message T> class LoanedSubscriber;

// This facade is supplied by reference on the dispatch thread. Retain an owned
// message with copy() before returning or handing work to another thread.
template <Message T> class ReadLoan {
    friend class detail::DispatchAccess;
    detail::ReadLease& lease_;

    explicit ReadLoan(detail::ReadLease& lease) : lease_(lease) {
    }

    const detail::ReadLease& checked() const {
        message::detail::validate_access(lease_.access);
        return lease_;
    }

public:
    ReadLoan(const ReadLoan&) = delete;
    ReadLoan& operator=(const ReadLoan&) = delete;

    auto data() const {
        return message::RecordRef<T, true>(lease_.access).data();
    }

    [[nodiscard]] vinc::Result<std::unique_ptr<T>> copy() const {
        auto result = detail::copy_read_loan(lease_, message::detail::record_type<T>(),
            [](message::detail::Binding binding) -> std::unique_ptr<BaseMessage> {
                return std::unique_ptr<T>(new T(message::detail::RecordAccess::bind<T>(std::move(binding))));
            });
        if (!result) {
            return std::unexpected(result.error());
        }

        return std::unique_ptr<T>(static_cast<T*>(result->release()));
    }

    const std::string& topic_name() const {
        return checked().topic;
    }

    const std::string& publisher_name() const {
        return checked().publisher;
    }

    std::uint64_t publisher_instance() const {
        return checked().instance;
    }

    std::uint64_t get_message_timestamp() const {
        return checked().timestamp;
    }

    std::uint64_t get_message_monotonic_timestamp() const {
        return checked().monotonic_timestamp;
    }

    std::uint64_t get_topic_count() const {
        return checked().count;
    }
};

// Move-only exclusive write access obtained from one Publisher. commit() consumes it.
// Dropping an uncommitted loan intentionally leaves that Publisher blocked from borrowing again.
template <Message T> class WriteLoan {
    friend class Publisher<T>;
    std::shared_ptr<detail::LoanCore> loan_;
    std::unique_ptr<T> value_;
    std::optional<PublishStatus> skip_reason_;

    explicit WriteLoan(PublishStatus reason) : skip_reason_(reason) {
    }

    WriteLoan(detail::LoanBinding binding)
        : loan_(std::move(binding.loan)),
          value_(new T(message::detail::RecordAccess::bind<T>(std::move(binding.binding)))) {
    }

public:
    WriteLoan(const WriteLoan&) = delete;
    WriteLoan& operator=(const WriteLoan&) = delete;
    WriteLoan(WriteLoan&& other) noexcept
        : loan_(std::move(other.loan_)), value_(std::move(other.value_)),
          skip_reason_(std::exchange(other.skip_reason_, std::nullopt)) {
    }

    WriteLoan& operator=(WriteLoan&& other) noexcept {
        if (this != &other) {
            detail::abandon(loan_);
            value_.reset();
            loan_ = std::move(other.loan_);
            value_ = std::move(other.value_);
            skip_reason_ = std::exchange(other.skip_reason_, std::nullopt);
        }

        return *this;
    }

    ~WriteLoan() {
        detail::abandon(loan_);
    }

    bool available() const noexcept {
        return value_ && detail::usable(loan_);
    }

    // Only a skipped acquisition has a reason. A moved, committed or revoked
    // loan is also unavailable, but it did not skip a reservation.
    std::optional<PublishStatus> skip_reason() const noexcept {
        return skip_reason_;
    }

    T* operator->() {
        if (!available()) {
            vinc::contract_violation("expired Message Bus write loan");
        }

        return value_.get();
    }

    T& operator*() {
        return *operator->();
    }
};

// Host-attached client used by Context. Application modules use their inherited Context.
// Registration may wait for the central BusManager; normal payload transfers use shared memory.
class Client {
    friend class detail::RuntimeAccess;
    friend class detail::ImageAccess;
    struct Impl;
    std::shared_ptr<Impl> impl_;
    explicit Client(std::shared_ptr<Impl>);
    vinc::Result<std::shared_ptr<detail::PublisherCore>> advertise_raw(std::string, std::uint64_t,
        PublisherOptions, std::string imported_publisher = {}, std::uint64_t demand = 0);
    vinc::Result<std::shared_ptr<detail::SubscriberCore>> subscribe_raw(std::string, std::uint64_t,
        SubscriberOptions, bool export_only = false, bool loaned = false);

public:
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client();
    vinc::Result<TopicPage> list_topics(std::string after = {});
    vinc::Result<TopicPage> query_topics(TopicQuery query, Deadline deadline);
    vinc::Result<TopicSummaryPage> query_topic_diagnostics(TopicQuery query, Deadline deadline);
    vinc::Result<std::optional<TopicDiagnostics>> inspect_topic(std::string name, Deadline deadline);
    vinc::Result<TopicDiagnosticsPage> inspect_topics(std::string after = {});
    // A timed-out read does not close the shared control session. Late replies
    // are retired without retaining pending slots; no automatic retry or payload mapping occurs.
    vinc::Result<std::vector<SubscriberInfo>> subscribers_info(std::string topic,
        Deadline deadline = std::chrono::steady_clock::now() + config::message_bus_request_timeout);
    vinc::Result<TopicConnectionsPage> list_topic_connections(ConnectionCursor after, vinc::Deadline deadline);

    template <Message T> vinc::Result<Publisher<T>> advertise(std::string topic, PublisherOptions options = {}) {
        auto publisher = advertise_raw(std::move(topic), T::schema().hash, options);
        if (!publisher) {
            return std::unexpected(publisher.error());
        }

        return Publisher<T>(std::move(*publisher));
    }

    template <Message T> vinc::Result<Subscriber<T>> subscribe(std::string topic, SubscriberOptions options = {}) {
        auto subscriber = subscribe_raw(std::move(topic), T::schema().hash, options);
        if (!subscriber) {
            return std::unexpected(subscriber.error());
        }

        return Subscriber<T>(std::move(*subscriber));
    }

    template <Message T> vinc::Result<LoanedSubscriber<T>> subscribe_loaned(std::string topic) {
        auto subscriber = subscribe_raw(std::move(topic), T::schema().hash,
            SubscriberOptions{.start = StartPosition::NewOnly}, false, true);
        if (!subscriber) {
            return std::unexpected(subscriber.error());
        }

        return LoanedSubscriber<T>(std::move(*subscriber));
    }
};

// Dedicated subscriptions have callback-scoped access only. No retained or polling reads.
template <Message T> class LoanedSubscriber {
    friend class Client;
    friend class detail::DispatchAccess;
    std::shared_ptr<detail::SubscriberCore> core_;

    explicit LoanedSubscriber(std::shared_ptr<detail::SubscriberCore> core) : core_(std::move(core)) {
    }

public:
    LoanedSubscriber(const LoanedSubscriber&) = delete;
    LoanedSubscriber& operator=(const LoanedSubscriber&) = delete;
    LoanedSubscriber(LoanedSubscriber&&) noexcept = default;

    LoanedSubscriber& operator=(LoanedSubscriber&& other) noexcept {
        if (this != &other) {
            detail::retire(core_);
            core_ = std::move(other.core_);
        }

        return *this;
    }

    ~LoanedSubscriber() {
        detail::retire(core_);
    }

    SubscriberStats stats() const {
        return detail::stats(core_);
    }

    // OperationInProgress leaves both the handle and the callback registered.
    vinc::Result<void> close() {
        return detail::close_loaned(core_);
    }
};

template <Message T> class Publisher {
    friend class Client;
    std::shared_ptr<detail::PublisherCore> core_;

    explicit Publisher(std::shared_ptr<detail::PublisherCore> publisher) : core_(std::move(publisher)) {
    }

public:
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;
    Publisher(Publisher&&) noexcept = default;

    Publisher& operator=(Publisher&& other) noexcept {
        if (this != &other) {
            detail::retire(core_);
            core_ = std::move(other.core_);
        }

        return *this;
    }

    ~Publisher() {
        detail::retire(core_);
    }

    // A reader timeout returns an unavailable loan without evicting the sample.
    vinc::Result<WriteLoan<T>> get_next() {
        auto binding = detail::borrow(core_, T::schema());
        if (!binding) {
            return std::unexpected(binding.error());
        }

        if (binding->skip_reason) {
            return WriteLoan<T>(*binding->skip_reason);
        }

        auto loan = binding->loan;
        try {
            return WriteLoan<T>(std::move(*binding));
        } catch (const std::bad_alloc&) {
            detail::construction_failed(core_, loan);
            return std::unexpected(vinc::Error{ErrorCode::ResourceExhausted, ErrorOperation::Borrow});
        }
    }

    // Seal without a payload copy, assign publication metadata, and expose the slot.
    // Saved references into this loan must not be used after a successful commit.
    vinc::Result<void> commit(WriteLoan<T>& loan) {
        if (!loan.value_) {
            return std::unexpected(vinc::Error{ErrorCode::InvalidLoan, ErrorOperation::Commit});
        }

        auto result = detail::commit(core_, loan.loan_, message::detail::RecordAccess::binding(*loan.value_));
        if (result || !detail::usable(loan.loan_)) {
            loan.value_.reset();
            loan.loan_.reset();
        }

        return result;
    }

    // Copy a local message into a reserved slot without consuming the source.
    // Reject an oversized packed image before reserving or modifying the ring buffer.
    vinc::Result<PublishStatus> push(const T& value) {
        return detail::push(core_, message::detail::RecordAccess::binding(value));
    }

    // Last synchronized endpoint count. A positive hint does not reserve delivery.
    std::uint32_t subscriber_count() const noexcept {
        return detail::subscriber_count(core_);
    }

    bool has_subscribers() const noexcept {
        return subscriber_count() != 0;
    }

    PublisherStats stats() const {
        return detail::stats(core_);
    }

    // Local use ends immediately. Success confirms central release, including Topic capacity.
    vinc::Result<void> close() {
        auto closing = std::move(core_);
        return detail::close_confirmed(closing);
    }
};

template <Message T> class Subscriber {
    friend class Client;
    friend class detail::DispatchAccess;
    std::shared_ptr<detail::SubscriberCore> core_;

    explicit Subscriber(std::shared_ptr<detail::SubscriberCore> subscriber) : core_(std::move(subscriber)) {
    }

    vinc::Result<std::unique_ptr<T>> receive(bool latest) {
        auto result = detail::read(
            core_, latest, T::schema(), [](message::detail::Binding binding) -> std::unique_ptr<BaseMessage> {
                return std::unique_ptr<T>(new T(message::detail::RecordAccess::bind<T>(std::move(binding))));
            });
        if (!result) {
            return std::unexpected(result.error());
        }

        return std::unique_ptr<T>(static_cast<T*>(result->release()));
    }

public:
    Subscriber(const Subscriber&) = delete;
    Subscriber& operator=(const Subscriber&) = delete;
    Subscriber(Subscriber&&) noexcept = default;

    Subscriber& operator=(Subscriber&& other) noexcept {
        if (this != &other) {
            detail::retire(core_);
            core_ = std::move(other.core_);
        }

        return *this;
    }

    ~Subscriber() {
        detail::retire(core_);
    }

    SubscriberStats stats() const {
        return detail::stats(core_);
    }

    // Return the newest currently visible message, even if already returned before.
    // Do not advance callback progress; return NoPublishedData when no source has retained data.
    vinc::Result<std::unique_ptr<T>> get_last() {
        return receive(true);
    }

    // Local use ends immediately. Success confirms central release, including Topic capacity.
    vinc::Result<void> close() {
        auto closing = std::move(core_);
        return detail::close_confirmed(closing);
    }
};
}
