#include "exchange.hpp"

namespace vinc::network {
void Exchange::retire(Link& link, Import& source) {
    const auto& body = source.assembly;
    if (!body.complete() && !body.discard) {
        payload_.release(link, body.size);
    }
    source.writer.reset();
}

bool Exchange::receive(Link& link, const wire::Chunk& chunk) {
    auto it = link.incoming.find(chunk.demand);
    if (it == link.incoming.end()) {
        // Frames already on the wire can precede the cancellation ACK.
        return link.cancelling.contains(chunk.demand);
    }

    auto& incoming = it->second;
    auto found = incoming.sources.find(chunk.publisher);
    if (found == incoming.sources.end() || chunk.size > found->second.maximum) {
        return false;
    }

    auto& source = found->second;
    auto& body = source.assembly;
    bool accept = false;
    if (chunk.offset == 0) {
        if (source.writer && source.writer->quarantined()) {
            source.invalid = true;
            incoming.failure = source.name + " incompatible typed fields";
            source.writer.reset();
        }
        accept = !source.invalid && Clock::now() >= source.retry && payload_.reserve(link, chunk.size);
    }
    if (!body.append(chunk, accept)) {
        // The connection is discarded, including all its reservations.
        return false;
    }
    if (!body.complete()) {
        source.progress = Clock::now() + config::network_io_timeout;
        return true;
    }

    source.progress = Deadline::max();
    if (!body.discard) {
        payload_.release(link, body.size);
        commit(incoming, source);
    } else if (!source.invalid) {
        incoming.meter->local.record(true);
        incoming.meter->dirty = true;
    }
    return true;
}

void Exchange::commit(Subscription& stream, Import& source) {
    auto image = std::move(source.assembly.buffer);
    auto& meter = *stream.meter;
    if (!source.writer) {
        auto writer = message_bus::detail::ImageAccess::advertise_import(
            client_, stream.demand.name, stream.demand.schema, source.name, stream.demand.id,
            {.slots = source.slots, .max_message_bytes = source.maximum});
        if (!writer) {
            stream.failure = source.name + " " + error_to_string(writer.error());
            source.retry = Clock::now() + config::network_refresh_interval;
            if (!writer.error().is(message_bus::ErrorCode::Closed)) {
                meter.local.record(true);
                meter.dirty = true;
            }
            return;
        }

        source.writer.emplace(std::move(*writer));
    }

    auto result = source.writer->try_push(std::move(image), source.assembly.utc);
    if (!result) {
        stream.failure = source.name + " " + error_to_string(result.error());
        source.invalid = source.writer->quarantined() || result.error().is(message_bus::ErrorCode::InvalidData) ||
                         result.error().is(message_bus::ErrorCode::TypeMismatch);
        if (source.invalid) {
            source.writer.reset();
        } else {
            meter.local.record(true);
            meter.dirty = true;
        }
        return;
    }

    if (*result != message_bus::PublishStatus::NoSubscribers) {
        meter.local.record(*result != message_bus::PublishStatus::Published);
        meter.dirty = true;
    }
}
}
