#pragma once
#include <vinc/module/context.hpp>

namespace vinc::detail {
// Designated framework integration seam, using the inherited Context and Host session.
// Keeping the returned handle alive enables dispatch; closing it does not join a callback.
struct ContextImageAccess {
    // Network image operations share this Host's existing Bus session. The
    // central still checks the caller's role on every privileged operation.
    static Result<std::reference_wrapper<message_bus::Client>> client(Context& context) {
        return context.client();
    }

    static Result<message_bus::detail::ImageSubscriber> subscribe(Context&, std::string topic,
        std::uint64_t schema_hash, std::function<void(message_bus::detail::ImageDelivery)> callback,
        message_bus::SubscriberOptions options = {});
};
}
