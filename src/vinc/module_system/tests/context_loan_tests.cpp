#include <vinc/module/context.hpp>
#include <vinc_messages/Frame.hpp>
#include <optional>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
using Loan = message_bus::ReadLoan<Frame>;
using Subscriber = message_bus::LoanedSubscriber<Frame>;
using Status = message_bus::PublishStatus;
constexpr auto address = "!contextNode/loan/frame";
constexpr message_bus::PublisherOptions options{
    .slots = 2, .max_message_bytes = 8192, .reader_wait_timeout = 0ms};
static_assert(!std::is_move_constructible_v<Loan> && !std::is_copy_constructible_v<Loan>);
static_assert(!std::is_assignable_v<decltype(std::declval<const Loan&>().data().sequence), std::uint64_t>);

void check(bool condition, const char* reason) {
    if (!condition) {
        throw std::runtime_error(reason);
    }
}

template<class T> auto take(Result<T> value) {
    if (!value) {
        throw std::runtime_error(error_to_string(value.error()));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*value);
    }
}

void check_busy(Subscriber& reader) {
    const auto close = reader.close();
    check(!close && close.error().is(message_bus::ErrorCode::OperationInProgress) &&
          close.error().is_operation(message_bus::ErrorOperation::CloseRegistration), "close must be retryable");
}
}

// A self-pair lets the callback wrap its writer deterministically without sleeps.
// Registration, release ACKs and mapped payloads still cross the real Host boundary.
void verify_context_loans(vinc::Context& context, std::string_view mode) {
    auto writer = take(context.advertise<Frame>(address, options));
    auto local = make_message<Frame>();
    local->data().sequence = 1;
    check(take(writer.push(*local)) == Status::Published, "before pairing");
    auto pending = take(writer.get_next());
    (*pending).data().sequence = 2;
    std::optional<Subscriber> reader;
    std::unique_ptr<Frame> owned;
    std::vector<std::uint64_t> seen;
    reader.emplace(take(context.subscribe_loaned<Frame>(address, [&](const Loan& loan) {
        const auto sequence = loan.data().sequence.get();
        seen.push_back(sequence);
        check(loan.topic_name() == address && loan.publisher_name() == "contextNode" &&
              loan.publisher_instance() != 0 && loan.get_message_timestamp() != 0 &&
              loan.get_message_monotonic_timestamp() != 0, "identity");
        if (sequence != 2) {
            return;
        }

        if (mode == "loan-error") {
            throw std::runtime_error("intentional read callback failure");
        }
        owned = take(loan.copy());
        check(owned->topic_name() == loan.topic_name() && owned->publisher_name() == loan.publisher_name() &&
              owned->publisher_instance() == loan.publisher_instance() &&
              owned->get_message_timestamp() == loan.get_message_timestamp() &&
              owned->get_message_monotonic_timestamp() == loan.get_message_monotonic_timestamp() &&
              owned->get_topic_count() == loan.get_topic_count(), "metadata lost on copy");
        check_busy(*reader);
        check(reader->stats().lost_messages == 0, "NewOnly counted as loss");
        if (mode == "loan-clear") {
            reader.reset();
            auto duplicate = context.subscribe_loaned<Frame>(address, [](const Loan&) {});
            check(!duplicate && duplicate.error().is(module_system::ErrorCode::BusFailed),
                  "destruction recycled the reader inside its callback");
        }

        check(take(writer.push(*local)) == Status::ReaderTimeout, "overwrote live loan");
        auto skipped = take(writer.get_next());
        check(!skipped.available() && skipped.skip_reason() == Status::ReaderTimeout, "lost timeout reason");
        check(loan.data().sequence.get() == 2, "live view changed");
    })));

    take(writer.commit(pending));
    local->data().sequence = 3;
    check(take(writer.push(*local)) == Status::Published, "after pairing");
    take(context.waitForWork());
    auto pumped = context.pumpOnce();
    if (mode == "loan-error") {
        check(!pumped, "exception must fail the pump");
        return;
    }

    const auto result = take(std::move(pumped));
    const auto stats = writer.stats();
    check(stats.reader_timeouts == 2 && stats.collisions == 2 && stats.published == 3, "timeout accounting");
    if (mode == "loan-clear") {
        check(result.callbacks == 1 && seen == std::vector<std::uint64_t>{2}, "work admitted after clear");
        reader.emplace(take(context.subscribe_loaned<Frame>(address, [&](const Loan& next) {
            seen.push_back(next.data().sequence.get());
        })));
    } else {
        check(result.callbacks == 2 && seen == std::vector<std::uint64_t>{2, 3}, "busy close suppressed delivery");
    }

    local->data().sequence = 4;
    check(take(writer.push(*local)) == Status::Published, "reader token not returned");
    check(take(context.pumpOnce()).callbacks == 1 && seen.back() == 4, "reader failed after wrap");
    check(owned && owned->data().sequence.get() == 2, "copy aliased ring");
    check(reader->stats().lost_messages == 0, "phantom loss");
    take(reader->close());
    take(writer.close());
}
