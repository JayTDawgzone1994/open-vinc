// RingBuffer publication and overwrite protection using generation-tagged shared atomic words.
// Atomic metadata selects a complete payload; the payload bytes themselves are not atomic.

#include <vinc/message_bus/detail/ring_buffer.hpp>
#include <vinc/message_bus/detail/notification_flag.hpp>
#include <vinc/osal/detail/shared_memory_create.hpp>
#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <random>
#include <thread>
#include <utility>
#ifdef VINC_MESSAGE_BUS_TESTING
#include "bus_test_hooks.hpp"
#endif

namespace vinc::message_bus::detail {
namespace {
constexpr std::uint64_t magic = 0x31474e495242564fULL;
// Slot lifecycle: empty -> writing -> ready -> draining -> writing.
// Draining blocks new readers before the writer waits for old-generation leases to clear.
constexpr unsigned gate_state_bits = 2;
constexpr std::uint64_t gate_state_mask = 3;
constexpr std::uint64_t maximum_generation = (UINT64_MAX >> gate_state_bits) - 1;
constexpr std::uint64_t ready = 1;
constexpr std::uint64_t draining = 2;
constexpr std::uint64_t writing = 3;

vinc::Error io(const vinc::Error& failure, ErrorOperation operation) {
    return vinc::wrap_error(ErrorCode::Io, operation, failure);
}

Result<void> remove_owned_name(const std::string& name, const std::shared_ptr<vinc::detail::ResourceNames>& resources) {
    auto unlinked = osal::SharedMemory::unlink_name(name);
    if (!unlinked && !unlinked.error().is(osal::ErrorCode::NotFound) &&
        !unlinked.error().is(osal::ErrorCode::Unsupported)) {
        return unlinked;
    }

    if (resources) {
        return resources->retire(name);
    }

    return {};
}

void unlink(const std::string& name, const std::shared_ptr<vinc::detail::ResourceNames>& resources = {}) noexcept {
    if (name.empty()) {
        return;
    }

    try {
        (void)remove_owned_name(name, resources);
    } catch (...) {
        // Keep the persisted record when cleanup cannot finish during unwinding.
    }
}

// During construction each name has exactly one rollback owner. The destination
// object already owns any handles/mappings, but only takes over name cleanup on success.
class PendingSharedName {
    enum class State { Inactive, Reserved, Owned };
    State state_ = State::Inactive;
    std::string& name_;
    const std::shared_ptr<vinc::detail::ResourceNames>& resources_;
    std::optional<NameCleanupFailure>& cleanup_;

    void retain_for_recovery(Error error) noexcept {
        state_ = State::Inactive;
        cleanup_ = NameCleanupFailure{std::move(name_), error};
    }

public:
    PendingSharedName(std::string& name, const std::shared_ptr<vinc::detail::ResourceNames>& resources,
                      std::optional<NameCleanupFailure>& cleanup)
        : name_(name), resources_(resources), cleanup_(cleanup) {}
    PendingSharedName(const PendingSharedName&) = delete;
    PendingSharedName& operator=(const PendingSharedName&) = delete;

    Result<void> reserve(ErrorOperation operation) {
        if (resources_) {
            auto reserved = resources_->reserve();
            if (!reserved) {
                return std::unexpected(io(reserved.error(), operation));
            }

            name_ = std::move(*reserved);
            state_ = State::Reserved;
        }
        return {};
    }

    Result<void> create(osal::SharedMemory& destination, std::uint64_t bytes, ErrorOperation operation) {
        osal::detail::SharedMemoryCreateAttempt attempt;
        // If OSAL unwinds without returning an ownership result, leave the
        // journal intact. Only a reported clean failure permits retirement.
        const auto before_create = std::exchange(state_, State::Inactive);
        auto memory = attempt.create(name_, bytes);
        if (!memory) {
            state_ = before_create;
            if (attempt.name_cleanup_error) {
                retain_for_recovery(*attempt.name_cleanup_error);
            }
            return std::unexpected(io(memory.error(), operation));
        }

        destination = std::move(*memory);
        state_ = State::Owned;
        return {};
    }

    void handoff() noexcept {
        state_ = State::Inactive;
    }

    ~PendingSharedName() {
        if (state_ == State::Inactive) {
            return;
        }
        try {
            // A reservation alone grants no right to unlink a colliding native name.
            auto result = state_ == State::Owned ? remove_owned_name(name_, resources_) : resources_->retire(name_);
            if (!result) {
                retain_for_recovery(result.error());
            }
        } catch (const std::bad_alloc&) {
            retain_for_recovery({ErrorCode::ResourceExhausted, ErrorOperation::CloseRegistration});
        } catch (const std::system_error& error) {
            retain_for_recovery({ErrorCode::Io, ErrorOperation::CloseRegistration, osal::native_error(error.code())});
        } catch (...) {
            retain_for_recovery({ErrorCode::Io, ErrorOperation::CloseRegistration});
        }
    }
};

std::uint64_t saturated_add(std::uint64_t a, std::uint64_t b) {
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}
}

// Storage owns validation/capacity diagnostics; this layer exposes Bus classifications.
vinc::Error storage_error(const vinc::Error& failure, ErrorOperation operation) noexcept {
    auto code = ErrorCode::InvalidData;
    if (failure.is(message::ErrorCode::CapacityExceeded)) {
        code = ErrorCode::CapacityExceeded;
    } else if (failure.is(message::ErrorCode::ResourceExhausted)) {
        code = ErrorCode::ResourceExhausted;
    } else if (failure.is(message::ErrorCode::TypeMismatch)) {
        code = ErrorCode::TypeMismatch;
    } else if (failure.is(message::ErrorCode::Closed)) {
        code = ErrorCode::Closed;
    }

    return vinc::wrap_error(code, operation, failure);
}

std::string shared_name(char suffix) {
    std::random_device random;
    constexpr int random_words = 2;
    constexpr int highest_nibble_shift = 28;
    constexpr int nibble_bits = 4;
    constexpr unsigned nibble_mask = 15;
    constexpr char hex[] = "0123456789abcdef";
    std::string name = "vb";
    for (int i = 0; i < random_words; ++i) {
        const auto word = random();
        for (int shift = highest_nibble_shift; shift >= 0; shift -= nibble_bits) {
            name += hex[(word >> shift) & nibble_mask];
        }
    }
    name += suffix;
    return name;
}

std::uint64_t RingBuffer::control_bytes(std::uint32_t slots, std::uint32_t readers) {
    return sizeof(RingBufferHeader) + std::uint64_t(slots) * sizeof(Slot) +
           std::uint64_t(readers) * sizeof(ReaderSlot);
}

RingBuffer::~RingBuffer() {
    if (creator_) {
        retire();
        if (control_) {
            unlink(descriptor.control, resources_);
        }

        if (data_) {
            unlink(descriptor.data, resources_);
        }
    }
}

vinc::Result<void> RingBuffer::map_control() {
#ifdef VINC_MESSAGE_BUS_TESTING
    auto mapping = testing::map_shared_memory(control_, control_bytes(descriptor.slots, descriptor.readers),
        osal::SharedMemoryAccess::ReadWrite, ErrorOperation::MapControl);
#else
    auto mapping = control_.map(control_bytes(descriptor.slots, descriptor.readers),
                                osal::SharedMemoryAccess::ReadWrite);
#endif
    if (!mapping) {
        return std::unexpected(io(mapping.error(), ErrorOperation::MapControl));
    }
    control_map_ = std::move(*mapping);
    return {};
}

vinc::Result<void> RingBuffer::initialize_control() {
    auto writable = control_map_.writable_bytes();
    if (!writable) {
        return std::unexpected(io(writable.error(), ErrorOperation::InitializeControl));
    }
    header_ = ::new (writable->data()) RingBufferHeader{};
    header_->magic = magic;
    header_->id = descriptor.id;
    header_->epoch = descriptor.epoch;
    header_->schema = descriptor.schema;
    header_->slots = descriptor.slots;
    header_->bytes = descriptor.bytes;
    header_->readers = descriptor.readers;
    // Shared ABI boundary: OS mappings are page-aligned; the 128-byte header and
    // 64-byte slot strides preserve alignment. The creator starts these trivial
    // objects' lifetimes below; open attaches to that same-version native layout.
    slots_ = reinterpret_cast<Slot*>(writable->data() + sizeof(RingBufferHeader));
    for (std::uint32_t i = 0; i < descriptor.slots; ++i) {
        ::new (slots_ + i) Slot{};
    }
    readers_ = reinterpret_cast<ReaderSlot*>(writable->data() + sizeof(RingBufferHeader) +
                                             descriptor.slots * sizeof(Slot));
    for (std::uint32_t i = 0; i < descriptor.readers; ++i) {
        ::new (readers_ + i) ReaderSlot{};
    }

    return {};
}

vinc::Result<void> RingBuffer::open_control() {
    auto memory = osal::SharedMemory::open(descriptor.control, osal::SharedMemoryAccess::ReadWrite);
    if (!memory) {
        return std::unexpected(io(memory.error(), ErrorOperation::OpenControl));
    }
    control_ = std::move(*memory);
    return {};
}

vinc::Result<void> RingBuffer::validate_control() {
    auto writable = control_map_.writable_bytes();
    if (!writable) {
        return std::unexpected(io(writable.error(), ErrorOperation::ValidateControl));
    }
    // Native shared-memory ABI: the creator initialized this trivial header before
    // advertising the mapping. OS page alignment satisfies its 64-byte alignment.
    header_ = reinterpret_cast<RingBufferHeader*>(writable->data());
    const auto& header = *header_;
    if (header.magic != magic || header.version != ring_buffer_layout_version || header.id != descriptor.id ||
        header.epoch != descriptor.epoch || header.schema != descriptor.schema || header.slots != descriptor.slots ||
        header.bytes != descriptor.bytes || header.readers != descriptor.readers) {
        return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::ValidateControl));
    }
    // Shared ABI boundary: OS mappings are page-aligned; the 128-byte header and
    // 64-byte slot strides preserve alignment. Objects were initialized by the
    // creator; attach requires the same native layout and OSAL shared-atomic ABI.
    slots_ = reinterpret_cast<Slot*>(writable->data() + sizeof(RingBufferHeader));
    readers_ = reinterpret_cast<ReaderSlot*>(writable->data() + sizeof(RingBufferHeader) +
                                             header.slots * sizeof(Slot));
    return {};
}

vinc::Result<void> RingBuffer::open_payload(osal::SharedMemoryAccess access) {
    auto data = osal::SharedMemory::open(descriptor.data, access);
    if (!data) {
        return std::unexpected(io(data.error(), ErrorOperation::OpenPayload));
    }
    data_ = std::move(*data);
    return {};
}

vinc::Result<void> RingBuffer::map_payload(osal::SharedMemoryAccess access) {
#ifdef VINC_MESSAGE_BUS_TESTING
    auto mapping = testing::map_shared_memory(data_, descriptor.slots * slot_stride(descriptor.bytes),
        access, ErrorOperation::MapPayload);
#else
    auto mapping = data_.map(descriptor.slots * slot_stride(descriptor.bytes), access);
#endif
    if (!mapping) {
        return std::unexpected(io(mapping.error(), ErrorOperation::MapPayload));
    }
    data_map_ = std::move(*mapping);
    return {};
}

vinc::Result<std::shared_ptr<RingBuffer>> RingBuffer::create(Descriptor descriptor) {
    RegistrationCleanupFailure cleanup;
    return create(std::move(descriptor), {}, cleanup);
}

vinc::Result<std::shared_ptr<RingBuffer>> RingBuffer::create(Descriptor descriptor,
    std::shared_ptr<vinc::detail::ResourceNames> resources, RegistrationCleanupFailure& cleanup) {
    if (descriptor.slots < minimum_ring_buffer_slots || descriptor.slots > maximum_ring_buffer_slots ||
        !descriptor.readers || descriptor.readers > maximum_ring_buffer_readers ||
        descriptor.bytes < minimum_message_bytes || descriptor.bytes > SIZE_MAX - payload_alignment_mask ||
        slot_stride(descriptor.bytes) > SIZE_MAX / descriptor.slots) {
        return std::unexpected(vinc::make_error(ErrorCode::InvalidArgument, ErrorOperation::CreateRingBuffer));
    }

    auto ring_buffer = std::make_shared<RingBuffer>();
    ring_buffer->descriptor = std::move(descriptor);
    ring_buffer->resources_ = std::move(resources);
    ring_buffer->writable_ = true;
    auto& layout = ring_buffer->descriptor;
    PendingSharedName control(layout.control, ring_buffer->resources_, cleanup.control);
    PendingSharedName payload(layout.data, ring_buffer->resources_, cleanup.payload);

    auto reserved_control = control.reserve(ErrorOperation::Advertise);
    if (!reserved_control) {
        return std::unexpected(reserved_control.error());
    }

    auto reserved_payload = payload.reserve(ErrorOperation::Advertise);
    if (!reserved_payload) {
        return std::unexpected(reserved_payload.error());
    }

    auto create_control_result = control.create(ring_buffer->control_, control_bytes(layout.slots, layout.readers),
                                                ErrorOperation::CreateControl);
    if (!create_control_result) {
        return std::unexpected(create_control_result.error());
    }

    auto map_control_result = ring_buffer->map_control();
    if (!map_control_result) {
        return std::unexpected(map_control_result.error());
    }

    auto initialize_control_result = ring_buffer->initialize_control();
    if (!initialize_control_result) {
        return std::unexpected(initialize_control_result.error());
    }

    auto create_payload_result = payload.create(ring_buffer->data_, layout.slots * slot_stride(layout.bytes),
                                                ErrorOperation::CreatePayload);
    if (!create_payload_result) {
        return std::unexpected(create_payload_result.error());
    }

    auto map_payload_result = ring_buffer->map_payload(osal::SharedMemoryAccess::ReadWrite);
    if (!map_payload_result) {
        return std::unexpected(map_payload_result.error());
    }

    shared_store(ring_buffer->header_->alive, 1);
    control.handoff();
    payload.handoff();
    ring_buffer->creator_ = true;
    return ring_buffer;
}

vinc::Result<std::shared_ptr<RingBuffer>> RingBuffer::open(Descriptor descriptor, bool writer) {
    if (descriptor.slots < minimum_ring_buffer_slots || !descriptor.readers ||
        descriptor.slots > maximum_ring_buffer_slots || descriptor.readers > maximum_ring_buffer_readers ||
        descriptor.bytes < minimum_message_bytes || descriptor.bytes > SIZE_MAX - payload_alignment_mask ||
        slot_stride(descriptor.bytes) > SIZE_MAX / descriptor.slots) {
        return std::unexpected(vinc::make_error(ErrorCode::Protocol, ErrorOperation::OpenRingBuffer));
    }

    auto ring_buffer = std::make_shared<RingBuffer>();
    ring_buffer->descriptor = std::move(descriptor);
    ring_buffer->writable_ = writer;

    auto open_control_result = ring_buffer->open_control();
    if (!open_control_result) {
        return std::unexpected(open_control_result.error());
    }

    auto map_control_result = ring_buffer->map_control();
    if (!map_control_result) {
        return std::unexpected(map_control_result.error());
    }

    auto validate_control_result = ring_buffer->validate_control();
    if (!validate_control_result) {
        return std::unexpected(validate_control_result.error());
    }

    const auto access = writer ? osal::SharedMemoryAccess::ReadWrite : osal::SharedMemoryAccess::ReadOnly;
    auto open_payload_result = ring_buffer->open_payload(access);
    if (!open_payload_result) {
        return std::unexpected(open_payload_result.error());
    }

    auto map_payload_result = ring_buffer->map_payload(access);
    if (!map_payload_result) {
        return std::unexpected(map_payload_result.error());
    }

    if (!ring_buffer->alive()) {
        return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::OpenRingBuffer));
    }

    return ring_buffer;
}

void RingBuffer::retire() noexcept {
    if (header_) {
        shared_store(header_->alive, 0);
    }
}

bool RingBuffer::alive() const noexcept {
    return header_ && shared_load(header_->alive) != 0;
}

void RingBuffer::clear_reader(std::uint32_t i) noexcept {
    if (i < descriptor.readers) {
        shared_store(readers_[i].token, 0);
    }
}

void RingBuffer::reset_reader(std::uint32_t i) noexcept {
    if (i < descriptor.readers) {
        clear_reader(i);
        shared_store(readers_[i].lost_messages, 0);
        shared_store(readers_[i].overwrite_events, 0);
        shared_store(readers_[i].oversized_messages, 0);
    }
}

// Draining irreversibly evicts the old sample. A finite wait must instead
// keep the nonzero generation with state zero so readers defer gap accounting.
Result<bool> RingBuffer::drain_readers(Slot& slot, std::uint64_t token, const std::atomic<bool>& closed,
                                       ReaderWait wait) {
    auto expected = token;
    const auto state = wait.mode == ReaderWait::Mode::Infinite ? draining : 0;
    if (!shared_compare_exchange(slot.gate, expected, (token & ~gate_state_mask) | state)) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::Reserve});
    }

    const auto occupied = [&] {
        for (std::uint32_t i = 0; i < descriptor.readers; ++i) {
            if (shared_load(readers_[i].token) == token) {
                return true;
            }
        }
        return false;
    };
    const bool held = occupied();
    // Start at the first observed collision. Accounting or a descheduled
    // writer must not give a finite wait a new budget.
    const auto started = held ? osal::monotonic_nanoseconds() : 0;
    if (!alive() || closed.load()) {
        return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Reserve});
    }
    if (!held) {
        return true;
    }

    // Neither metadata nor bytes have changed. A late reader validating the
    // restored token can safely read exactly the same publication.
    const bool timed = wait.mode == ReaderWait::Mode::Timed;
    const auto restore = [&] {
        shared_store(slot.gate, token);
        if (timed) {
            shared_store(header_->reader_timeouts, saturated_add(shared_load(header_->reader_timeouts), 1));
        }
        return false;
    };

    shared_store(header_->collisions, saturated_add(shared_load(header_->collisions), 1));
    if (wait.mode == ReaderWait::Mode::Import || (timed && !wait.budget_ns)) {
        return restore();
    }

    shared_store(header_->wait_start, started);
#ifdef VINC_MESSAGE_BUS_TESTING
    if (testing::after_reader_collision) {
        testing::after_reader_collision();
    }
#endif
    std::uint32_t attempts = 0;
    for (;;) {
        const bool still_held = occupied();
        const bool stopped = !alive() || closed.load();
        // A writer rescheduled after its deadline cannot claim the slot even
        // if all readers have since left. Never form an overflowing deadline.
        const auto elapsed = osal::monotonic_nanoseconds() - started;
        const bool expired = timed && elapsed >= wait.budget_ns;
        if (stopped || expired || !still_held) {
            shared_store(header_->wait_total, saturated_add(shared_load(header_->wait_total), elapsed));
            shared_store(header_->wait_max, (std::max)(shared_load(header_->wait_max), elapsed));
            shared_store(header_->wait_start, 0);
            if (stopped) {
                return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Reserve});
            }
            if (expired) {
                return restore();
            }
            return true;
        }

        if (attempts + 1 < config::message_bus_reader_sleep_threshold) {
            ++attempts;
            std::this_thread::yield();
        } else {
            std::chrono::nanoseconds delay = config::message_bus_reader_retry_interval;
            if (timed) {
                delay = (std::min)(delay, std::chrono::nanoseconds(wait.budget_ns - elapsed));
            }
            std::this_thread::sleep_for(delay);
        }
    }
}

// Only one writer operation may enter for a Publisher. Never skip a physical
// slot or grant writable bytes while the previous generation is protected.
Result<std::optional<Reservation>> RingBuffer::reserve(const std::atomic<bool>& closed, ReaderWait wait) {
    if (!writable_ || !alive() || closed.load()) {
        return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Reserve));
    }

    const auto head = shared_load(header_->head);
    const auto generation = shared_load(header_->generation);
    if (head == UINT64_MAX || generation >= maximum_generation) {
        return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::Reserve));
    }

    const auto index = static_cast<std::uint32_t>(head % descriptor.slots);
    auto& slot = slots_[index];
    const auto old_token = shared_load(slot.gate);
    if ((old_token & gate_state_mask) == ready) {
        const auto drained = drain_readers(slot, old_token, closed, wait);
        if (!drained) {
            return std::unexpected(drained.error());
        }
        if (!*drained) {
            return std::nullopt;
        }
    } else if (old_token != 0) {
        return std::unexpected(vinc::make_error(ErrorCode::OutstandingLoan, ErrorOperation::Reserve));
    }

    shared_store(header_->generation, generation + 1);
    shared_store(slot.gate, ((generation + 1) << gate_state_bits) | writing);
    auto bytes = data_map_.writable_bytes();
    if (!bytes) {
        return std::unexpected(io(bytes.error(), ErrorOperation::Reserve));
    }

    return Reservation{index, head + 1, generation + 1,
                       bytes->subspan(index * slot_stride(descriptor.bytes), descriptor.bytes)};
}

// Publish metadata first, then the ready token, then head. Readers must observe
// both readiness and a sequence no newer than head before treating a slot as published.
vinc::Result<void> RingBuffer::publish(const Reservation& reservation, std::uint64_t bytes, std::uint64_t timestamp,
                                 std::uint64_t monotonic_timestamp, std::uint64_t count) {
    auto valid = validate_publication(reservation, bytes);
    if (!valid) {
        return valid;
    }

    finish_publication(reservation, bytes, timestamp, monotonic_timestamp, count);
    return {};
}

Result<void> RingBuffer::publish_counted(const Reservation& reservation, std::uint64_t bytes,
                                         std::uint64_t timestamp, std::uint64_t monotonic_timestamp,
                                         NamedCounter& counter) {
    auto valid = validate_publication(reservation, bytes);
    if (!valid) {
        return valid;
    }

    auto count = counter.next(descriptor.epoch ? this : nullptr);
    if (!count) {
        return std::unexpected(count.error());
    }

    // Once admitted, finish only on this pinned mapping. Retirement can
    // hide the old history but cannot transfer the slot into a new epoch.
    finish_publication(reservation, bytes, timestamp, monotonic_timestamp, *count);
    return {};
}

Result<void> RingBuffer::validate_publication(const Reservation& reservation, std::uint64_t bytes) {
    if (!alive()) {
        return std::unexpected(vinc::make_error(ErrorCode::Closed, ErrorOperation::Publish));
    }

    auto& slot = slots_[reservation.slot];
    if (!writable_ || !bytes || bytes > descriptor.bytes ||
        shared_load(slot.gate) != ((reservation.generation << gate_state_bits) | writing)) {
        return std::unexpected(vinc::make_error(ErrorCode::InvalidLoan, ErrorOperation::Publish));
    }

    return {};
}

void RingBuffer::finish_publication(const Reservation& reservation, std::uint64_t bytes,
                                    std::uint64_t timestamp, std::uint64_t monotonic_timestamp,
                                    std::uint64_t count) noexcept {
    auto& slot = slots_[reservation.slot];
    shared_store(slot.sequence, reservation.sequence);
    shared_store(slot.timestamp, timestamp);
    shared_store(slot.monotonic_timestamp, monotonic_timestamp);
    shared_store(slot.count, count);
    shared_store(slot.size, bytes);
    shared_store(slot.gate, (reservation.generation << gate_state_bits) | ready);
    // A ready slot above head is still unpublished. This is the publication point.
    shared_store(header_->head, reservation.sequence);
}

void RingBuffer::abandon(const Reservation& reservation) noexcept {
    auto expected = (reservation.generation << gate_state_bits) | writing;
    (void)shared_compare_exchange(slots_[reservation.slot].gate, expected, 0);
}

// Find a currently readable sequence within the retained window. This is only a
// metadata candidate: the caller must protect/revalidate it before touching payload bytes.
std::optional<Metadata> RingBuffer::candidate(std::uint64_t cursor, bool latest, std::uint64_t upper, bool* retry) {
    if (!alive()) {
        return {};
    }

    const auto published = shared_load(header_->head);
    const auto head = (std::min)(published, upper);
    if (!head || (!latest && cursor >= head)) {
        return {};
    }

    const auto oldest = published >= descriptor.slots ? published - descriptor.slots + 1 : 1;
    if (!latest && oldest > head) {
        return {};
    }
    auto sequence = latest ? head : (std::max)(oldest, cursor + 1);
    for (;;) {
        const auto index = static_cast<std::uint32_t>((sequence - 1) % descriptor.slots);
        auto& slot = slots_[index];
        auto gate = shared_load(slot.gate);
        if ((gate & gate_state_mask) == ready) {
            Metadata metadata{shared_load(slot.sequence),
                              shared_load(slot.timestamp),
                              shared_load(slot.monotonic_timestamp),
                              shared_load(slot.count),
                              shared_load(slot.size),
                              gate,
                              index};
            gate = shared_load(slot.gate);
            if (metadata.sequence == sequence && metadata.token == gate &&
                metadata.size >= minimum_message_bytes && metadata.size <= descriptor.bytes) {
                return metadata;
            }
        }

        if (gate && !(gate & gate_state_mask)) {
            // The writer may restore this exact sample. Do not skip past it
            // or report a gap while waiting for that decision.
            if (retry) {
                *retry = true;
            }
            return {};
        }

        if (latest || sequence == head) {
            return {};
        }
        ++sequence;
    }
}

// Announce first, then recheck the exact generation/state. If the writer won the
// race, discard this candidate and retry without copying any potentially changing bytes.
bool RingBuffer::protect(const Metadata& metadata, std::uint32_t reader_index) {
    if (reader_index >= descriptor.readers) {
        return false;
    }
    // SC announce/revalidate pairs with the writer's SC close/scan. If validation
    // precedes close, scan observes this lease (or its completed release). If the
    // scan preceded announcement, validation sees closed/new generation.
    shared_store(readers_[reader_index].token, metadata.token);
    if (alive() && shared_load(slots_[metadata.slot].gate) == metadata.token) {
        return true;
    }

    clear_reader(reader_index);
    return false;
}

void RingBuffer::unprotect(std::uint32_t reader_index) noexcept {
    clear_reader(reader_index);
}

std::span<const std::byte> RingBuffer::payload(const Metadata& metadata) const {
    return data_map_.bytes().subspan(metadata.slot * slot_stride(descriptor.bytes), metadata.size);
}

std::uint64_t RingBuffer::shared_bytes() const noexcept {
    return control_bytes(descriptor.slots, descriptor.readers) +
           descriptor.slots * slot_stride(descriptor.bytes);
}

PublisherStats RingBuffer::stats(std::uint32_t requested) {
    PublisherStats snapshot;
    snapshot.requested_slots = requested;
    snapshot.effective_slots = descriptor.slots;
    snapshot.max_message_bytes = descriptor.bytes;
    snapshot.shared_bytes = shared_bytes();
    snapshot.published = shared_load(header_->head);
    snapshot.collisions = shared_load(header_->collisions);
    snapshot.total_wait_ns = shared_load(header_->wait_total);
    snapshot.longest_wait_ns = shared_load(header_->wait_max);
    const auto start = shared_load(header_->wait_start);
    if (start) {
        snapshot.current_wait_ns = osal::monotonic_nanoseconds() - start;
    }
    snapshot.reader_timeouts = shared_load(header_->reader_timeouts);

    return snapshot;
}

NotificationFlagMapping::~NotificationFlagMapping() {
    if (creator_) {
        unlink(name_, resources_);
    }
}

Result<void> NotificationFlagMapping::map(std::uint64_t owner, bool initialize) {
    const auto operation = initialize ? ErrorOperation::PrepareNotificationFlag : ErrorOperation::OpenNotificationFlag;
    auto mapped = memory_.map(sizeof(NotificationFlag), osal::SharedMemoryAccess::ReadWrite);
    if (!mapped) {
        return std::unexpected(io(mapped.error(), operation));
    }
    mapping_ = std::move(*mapped);
    auto bytes = mapping_.writable_bytes();
    if (!bytes) {
        return std::unexpected(io(bytes.error(), operation));
    }

    // A page-aligned mapping covers the whole fixed layout. Only the exclusive
    // creator starts its lifetime, then publishes the format word last.
    if (initialize) {
        flag_ = ::new (bytes->data()) NotificationFlag{};
        shared_store(flag_->owner, owner);
        shared_store(flag_->format, NotificationFlag::signature);
    } else {
        flag_ = reinterpret_cast<NotificationFlag*>(bytes->data());
        if (shared_load(flag_->format) != NotificationFlag::signature || shared_load(flag_->owner) != owner) {
            return std::unexpected(Error{ErrorCode::InvalidData, operation});
        }
    }
    return {};
}

Result<std::shared_ptr<NotificationFlagMapping>> NotificationFlagMapping::create(std::uint64_t owner,
    std::shared_ptr<vinc::detail::ResourceNames> resources, std::optional<NameCleanupFailure>& cleanup) {
    cleanup.reset();
    auto flag = std::make_shared<NotificationFlagMapping>();
    flag->resources_ = std::move(resources);
    if (!flag->resources_) {
        flag->name_ = shared_name('h');
    }

    PendingSharedName pending(flag->name_, flag->resources_, cleanup);
    auto reserved = pending.reserve(ErrorOperation::PrepareNotificationFlag);
    if (!reserved) {
        return std::unexpected(reserved.error());
    }
    auto created = pending.create(flag->memory_, sizeof(NotificationFlag), ErrorOperation::PrepareNotificationFlag);
    if (!created) {
        return std::unexpected(created.error());
    }
    auto mapped = flag->map(owner, true);
    if (!mapped) {
        return std::unexpected(mapped.error());
    }

    pending.handoff();
    flag->creator_ = true;
    return flag;
}

Result<std::shared_ptr<NotificationFlagMapping>> NotificationFlagMapping::open(std::uint64_t owner, std::string_view name) try {
    auto opened = osal::SharedMemory::open(name, osal::SharedMemoryAccess::ReadWrite);
    if (!opened) {
        return std::unexpected(io(opened.error(), ErrorOperation::OpenNotificationFlag));
    }
    auto flag = std::make_shared<NotificationFlagMapping>();
    flag->memory_ = std::move(*opened);
    flag->name_ = name;
    auto mapped = flag->map(owner, false);
    if (!mapped) {
        return std::unexpected(mapped.error());
    }
    return flag;
} catch (const std::bad_alloc&) {
    // Mapping is optional on both sides. A failed local allocation must
    // not disconnect the control session or suppress the ordinary wake.
    return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::OpenNotificationFlag});
}

NamedCounter::~NamedCounter() {
    if (creator) {
        unlink(name, resources);
    }
}

namespace {
// Retain each successful mapping in the owner before the next fallible step.
// The owner unmaps/closes it, and only the creator unlinks the name on failure.
vinc::Result<void> map_counter(NamedCounter& counter) {
#ifdef VINC_MESSAGE_BUS_TESTING
    auto map = testing::map_shared_memory(counter.memory, sizeof(SharedWord),
        osal::SharedMemoryAccess::ReadWrite, ErrorOperation::MapCounter);
#else
    auto map = counter.memory.map(sizeof(SharedWord), osal::SharedMemoryAccess::ReadWrite);
#endif
    if (!map) {
        return std::unexpected(io(map.error(), ErrorOperation::MapCounter));
    }

    counter.mapping = std::move(*map);
    return {};
}

vinc::Result<void> initialize_counter(NamedCounter& counter, std::uint64_t initial) {
    auto mapped = map_counter(counter);
    if (!mapped) {
        return mapped;
    }

    auto bytes = counter.mapping.writable_bytes();
    if (!bytes) {
        return std::unexpected(io(bytes.error(), ErrorOperation::InitializeCounter));
    }
    ::new (bytes->data()) SharedWord{initial};
    return {};
}
}

vinc::Result<std::shared_ptr<NamedCounter>> NamedCounter::create(std::string name) {
    std::optional<NameCleanupFailure> cleanup_failure;
    return create(std::move(name), {}, cleanup_failure);
}

vinc::Result<std::shared_ptr<NamedCounter>> NamedCounter::create(std::string name,
    std::shared_ptr<vinc::detail::ResourceNames> resources, std::optional<NameCleanupFailure>& cleanup_failure,
    std::uint64_t initial) {
    cleanup_failure.reset();
    auto counter = std::make_shared<NamedCounter>();
    counter->name = std::move(name);
    counter->resources = std::move(resources);
    PendingSharedName pending(counter->name, counter->resources, cleanup_failure);
    auto reserved = pending.reserve(ErrorOperation::CreateTopic);
    if (!reserved) {
        return std::unexpected(reserved.error());
    }

    auto created = pending.create(counter->memory, sizeof(SharedWord), ErrorOperation::CreateCounter);
    if (!created) {
        return std::unexpected(created.error());
    }

    auto initialized = initialize_counter(*counter, initial);
    if (!initialized) {
        return std::unexpected(initialized.error());
    }

    pending.handoff();
    counter->creator = true;
    return counter;
}

vinc::Result<std::shared_ptr<NamedCounter>> NamedCounter::open(std::string name) {
    auto counter = std::make_shared<NamedCounter>();
    counter->name = std::move(name);
    auto memory = osal::SharedMemory::open(counter->name, osal::SharedMemoryAccess::ReadWrite);
    if (!memory) {
        return std::unexpected(io(memory.error(), ErrorOperation::OpenCounter));
    }

    counter->memory = std::move(*memory);
    auto mapped = map_counter(*counter);
    if (!mapped) {
        return std::unexpected(mapped.error());
    }

    return counter;
}

Result<void> TopicCounter::activate(const std::shared_ptr<vinc::detail::ResourceNames>& resources,
                                    std::optional<NameCleanupFailure>& cleanup) {
    cleanup.reset();
    if (active_) {
        return {};
    }

    auto counter = NamedCounter::create(resources ? std::string{} : shared_name('t'), resources, cleanup, saved_);
    if (!counter) {
        return std::unexpected(counter.error());
    }

    active_ = std::move(*counter);
    return {};
}

Result<void> TopicCounter::seal_and_release() {
    if (!active_) {
        return {};
    }

    auto word = active_->word();
    if (!word) {
        return std::unexpected(word.error());
    }

    // All rings have retired. A delayed writer either incremented before this
    // CAS (and is included) or sees the terminal value and cannot increment.
    // UINT64_MAX already means exhausted, including when reached naturally.
    auto last = shared_load(**word);
    while (last != UINT64_MAX && !shared_compare_exchange(**word, last, UINT64_MAX)) {
        // compare_exchange refreshed last with the winning publication.
    }
    saved_ = last;
    active_.reset();
    return {};
}

Result<SharedWord*> NamedCounter::word() {
    auto bytes = mapping.writable_bytes();
    if (!bytes) {
        return std::unexpected(io(bytes.error(), ErrorOperation::NextCount));
    }
    // NamedCounter maps exactly one aligned SharedWord. create() began its lifetime;
    // participants access that same native layout only through OSAL shared atomics.
    return reinterpret_cast<SharedWord*>(bytes->data());
}

// Allocate a topic-wide diagnostic count. It does not serialize ring buffer publication
// and is not the FIFO merge key; stop before wrapping and reusing an old count.
vinc::Result<std::uint64_t> NamedCounter::next(const RingBuffer* source) {
    auto current = word();
    if (!current) {
        return std::unexpected(current.error());
    }

    auto& counter = **current;
    auto value = shared_load(counter);
    for (;;) {
        if (source && !source->alive()) {
            return std::unexpected(Error{ErrorCode::Closed, ErrorOperation::Publish});
        }

        if (value == UINT64_MAX) {
            return std::unexpected(vinc::make_error(ErrorCode::ResourceExhausted, ErrorOperation::NextCount));
        }

#ifdef VINC_MESSAGE_BUS_TESTING
        if (testing::before_count_claim) {
            testing::before_count_claim();
        }
#endif
        if (shared_compare_exchange(counter, value, value + 1)) {
            return value + 1;
        }
    }
}
}
