#pragma once
#include <vinc/message_bus/message_bus.hpp>
#include <vinc/message_bus/detail/image_subscription.hpp>
#include <vector>

namespace vinc::message_bus::detail {
// Local metadata only. Capturing never holds shared reader protection across user code.
struct ReadBoundary {
    std::uint64_t publisher;
    std::uint64_t upper;
};
using ReadBatch = std::vector<ReadBoundary>;
// Local scheduling hint only. False skips this pass, never the next recheck.
// True includes uncertain state. Only capture/read can admit work or report errors.
bool needs_dispatch(const std::shared_ptr<SubscriberCore>&);
Result<ReadBatch> capture(const std::shared_ptr<SubscriberCore>&);
Result<std::unique_ptr<BaseMessage>> read_batch(const std::shared_ptr<SubscriberCore>&,
    const ReadBatch&, const message::detail::Schema&, Factory);
Result<ImageDelivery> read_image_batch(const std::shared_ptr<SubscriberCore>&, const ReadBatch&);
Result<std::unique_ptr<ReadLease>> read_loan_batch(const std::shared_ptr<SubscriberCore>&,
    const ReadBatch&, const message::detail::Schema&);
bool closed(const std::shared_ptr<SubscriberCore>&) noexcept;
Result<void> enable_notifications(const std::shared_ptr<SubscriberCore>&);

struct Attachment;
std::vector<Attachment> inspect_sources(const std::shared_ptr<SubscriberCore>&);

class DispatchAccess {
public:
    template <Message T>
    static std::shared_ptr<SubscriberCore> core(const LoanedSubscriber<T>& subscriber) {
        return subscriber.core_;
    }

    template <Message T>
    static ReadLoan<T> loan(ReadLease& lease) {
        return ReadLoan<T>(lease);
    }

    // A language adapter can leave the user callback before it leaves native
    // dispatch. End the pin before running exception formatting or finalizers.
    template <Message T>
    static void finish(const ReadLoan<T>& loan) noexcept {
        loan.lease_.finish();
    }

    template <Message T>
    static const message::detail::Access& access(const ReadLoan<T>& loan) {
        return loan.lease_.access;
    }

    static std::shared_ptr<SubscriberCore> core(const ImageSubscriber& subscriber) {
        return ImageAccess::core(subscriber);
    }
    template <Message T>
    static std::shared_ptr<SubscriberCore> core(const Subscriber<T>& subscriber) {
        return subscriber.core_;
    }
};
}
