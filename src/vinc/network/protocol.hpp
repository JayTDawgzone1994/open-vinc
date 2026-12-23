#pragma once
#include "statistics.hpp"
#include "transport.hpp"
#include <vinc/detail/instance_name.hpp>

namespace vinc::network::wire {
using Bytes = std::vector<std::byte>;
using View = std::span<const std::byte>;
inline constexpr std::size_t name_bytes = 256;
inline constexpr std::size_t chunk_bytes = max_frame_bytes - 128;
inline constexpr std::uint32_t magic = 0x56494e43;
inline constexpr std::uint16_t version = 1;
// A burst of small samples can arrive in one scheduler tick. Allow the
// source depth up to a bounded metadata count and two default payloads.
inline constexpr std::size_t maximum_import_slots = 64;
inline constexpr auto small_ring_bytes = config::network_import_slots * config::message_bus_default_message_bytes;
constexpr std::uint32_t import_slots(std::uint64_t maximum, std::uint32_t source_slots) {
    const auto slots = std::min<std::uint64_t>({source_slots, maximum_import_slots, small_ring_bytes / maximum});
    return static_cast<std::uint32_t>(std::max<std::uint64_t>(slots, config::network_import_slots));
}

enum class Kind : std::uint8_t {
    Invalid, Beacon, Hello, Ping, Subscribe, Cancel, Status, Source, Retire, Data,
    Report, List, Page, Cancelled
};

enum class Status : std::uint8_t { Waiting, Active, Mismatch, Busy };

class Writer {
    Bytes buffer_;
public:
    explicit Writer(Kind kind);
    void u8(std::uint8_t n);
    void u16(std::uint16_t n);
    void u32(std::uint32_t n);
    void u64(std::uint64_t n);
    void text(std::string_view value);
    void append(View value);
    Bytes take();
};

class Reader {
    View remaining_;
    bool valid_ = true;
public:
    Kind kind = Kind::Invalid;
    explicit Reader(View bytes);
    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    std::string text(std::size_t maximum = name_bytes);
    View rest();
    bool done() const;
};

struct Identity {
    std::string name;
    std::uint64_t vid;
    std::uint16_t port;
};

Bytes identity(Kind kind, const Identity& value);
std::optional<Identity> identity(Reader& input);
bool topic_name(std::string_view value);

struct Chunk {
    std::uint64_t demand;
    std::uint64_t publisher;
    std::uint64_t sequence;
    std::uint64_t utc;
    std::uint32_t size;
    std::uint32_t offset;
    View bytes;
};
Bytes data(const Chunk& chunk);
std::optional<Chunk> data(Reader& input);

// Reject inconsistent fragments before publication. An overloaded receiver
// can track offsets without retaining the rejected body.
struct Assembly {
    std::uint64_t sequence = 0;
    std::uint64_t utc = 0;
    std::uint32_t size = 0;
    std::uint32_t received = 0;
    bool discard = false;
    Bytes buffer;
    bool append(const Chunk& chunk, bool accept);
    bool complete() const { return received == size; }
};
}
