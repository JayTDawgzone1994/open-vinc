#include "protocol.hpp"

namespace vinc::network::wire {
Writer::Writer(Kind kind) {
    u32(magic);
    u16(version);
    u8(static_cast<std::uint8_t>(kind));
}

void Writer::u8(std::uint8_t n) {
    buffer_.push_back(static_cast<std::byte>(n));
}

void Writer::u16(std::uint16_t n) {
    u8(static_cast<std::uint8_t>(n >> 8));
    u8(static_cast<std::uint8_t>(n));
}

void Writer::u32(std::uint32_t n) {
    u16(static_cast<std::uint16_t>(n >> 16));
    u16(static_cast<std::uint16_t>(n));
}

void Writer::u64(std::uint64_t n) {
    u32(static_cast<std::uint32_t>(n >> 32));
    u32(static_cast<std::uint32_t>(n));
}

void Writer::text(std::string_view value) {
    // All encoded strings originate in bounded protocol fields.
    u16(static_cast<std::uint16_t>(value.size()));
    append(std::as_bytes(std::span(value)));
}

void Writer::append(View bytes) {
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

Bytes Writer::take() {
    return std::move(buffer_);
}

Reader::Reader(View bytes) : remaining_(bytes) {
    if (bytes.size() > max_frame_bytes || u32() != magic || u16() != version) {
        valid_ = false;
        return;
    }

    const auto code = u8();
    if (code == 0 || code > static_cast<std::uint8_t>(Kind::Cancelled)) {
        valid_ = false;
        return;
    }

    kind = static_cast<Kind>(code);
}

std::uint8_t Reader::u8() {
    if (remaining_.empty()) {
        valid_ = false;
        return 0;
    }

    auto value = std::to_integer<std::uint8_t>(remaining_.front());
    remaining_ = remaining_.subspan(1);
    return value;
}

std::uint16_t Reader::u16() {
    const auto prefix = u8();
    return static_cast<std::uint16_t>((prefix << 8) | u8());
}

std::uint32_t Reader::u32() {
    const auto prefix = std::uint32_t{u16()};
    return (prefix << 16) | u16();
}

std::uint64_t Reader::u64() {
    const auto prefix = std::uint64_t{u32()};
    return (prefix << 32) | u32();
}

std::string Reader::text(std::size_t maximum) {
    const auto size = u16();
    if (!valid_ || size > maximum || size > remaining_.size()) {
        valid_ = false;
        return {};
    }

    std::string value(size, '\0');
    for (auto& ch : value) {
        ch = static_cast<char>(u8());
        if (ch == '\0') {
            valid_ = false;
        }
    }
    return value;
}

View Reader::rest() {
    auto data = remaining_;
    remaining_ = {};
    return data;
}

bool Reader::done() const {
    return valid_ && remaining_.empty();
}

Bytes identity(Kind kind, const Identity& value) {
    Writer w(kind);
    w.text(value.name);
    w.u64(value.vid);
    w.u16(value.port);
    w.u16(static_cast<std::uint16_t>(config::network_discovery_lease.count()));
    if (kind == Kind::Hello) {
        w.u32(static_cast<std::uint32_t>(chunk_bytes));
        w.u32(static_cast<std::uint32_t>(config::network_message_bytes));
    }
    return w.take();
}

std::optional<Identity> identity(Reader& input) {
    Identity value{input.text(vinc::detail::maximum_instance_name_bytes), input.u64(), input.u16()};
    auto lease = input.u16();
    if (input.kind == Kind::Hello &&
        (input.u32() != chunk_bytes || input.u32() != config::network_message_bytes)) {
        return {};
    }
    if (!input.done() || !vinc::detail::valid_instance_name(value.name) || !value.vid ||
        !value.port || lease != config::network_discovery_lease.count()) {
        return {};
    }

    return value;
}

bool topic_name(std::string_view value) {
    return !value.empty() && value.size() <= name_bytes && !value.starts_with('@') && !value.starts_with('!') &&
           value.find('.') == value.npos && value.find('\0') == value.npos;
}

Bytes data(const Chunk& chunk) {
    Writer w(Kind::Data);
    w.u64(chunk.demand);
    w.u64(chunk.publisher);
    w.u64(chunk.sequence);
    w.u64(chunk.utc);
    w.u32(chunk.size);
    w.u32(chunk.offset);
    w.append(chunk.bytes);
    return w.take();
}

std::optional<Chunk> data(Reader& input) {
    Chunk chunk{input.u64(), input.u64(), input.u64(), input.u64(), input.u32(), input.u32(), input.rest()};
    if (!input.done() || !chunk.demand || !chunk.publisher || !chunk.sequence ||
        chunk.size > config::network_message_bytes || chunk.offset >= chunk.size ||
        chunk.bytes.size() != std::min<std::size_t>(chunk_bytes, chunk.size - chunk.offset)) {
        return {};
    }

    return chunk;
}

bool Assembly::append(const Chunk& chunk, bool accept) {
    if (chunk.offset == 0) {
        if (!complete() || sequence >= chunk.sequence) {
            return false;
        }

        sequence = chunk.sequence;
        utc = chunk.utc;
        size = chunk.size;
        received = 0;
        discard = !accept;
        buffer.clear();
        if (accept) {
            buffer.reserve(size);
        }
    }
    if (sequence != chunk.sequence || size != chunk.size || received != chunk.offset ||
        utc != chunk.utc || chunk.bytes.size() > size - received) {
        return false;
    }

    if (!discard) {
        buffer.insert(buffer.end(), chunk.bytes.begin(), chunk.bytes.end());
    }
    received += static_cast<std::uint32_t>(chunk.bytes.size());
    return true;
}
}
