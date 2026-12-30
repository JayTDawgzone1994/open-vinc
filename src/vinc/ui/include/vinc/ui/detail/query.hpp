#pragma once
#include <vinc/ui/error.hpp>
#include <cstdint>
#include <string>

namespace vinc::ui::detail {
enum class QueryKind { Topics, Diagnostics, Preview, Modules, Connections };
// These values are part of the versioned Graph cursor.
enum class QueryVisibility : std::uint8_t { All = 0, Subscribed = 1, InUse = 2 };

// One page or one named Topic. HTTP never invokes Context directly.
struct Query {
    QueryKind kind = QueryKind::Topics;
    std::string cursor;
    std::string search;
    std::uint64_t schema = 0;
    std::string topic;
    QueryVisibility visibility = QueryVisibility::All;
};

// HTTP only handles the query envelope. The Module checks that these bounds
// cover Bus keys and cursors without linking the HTTP server to the Bus.
inline constexpr std::size_t dedicated_key_bytes = 516;
inline constexpr std::size_t query_cursor_bytes = 2624;
inline constexpr std::size_t query_response_bytes = 256 * 1024;
inline constexpr unsigned topic_api_version = 4;
inline constexpr unsigned graph_api_version = 6;
}
