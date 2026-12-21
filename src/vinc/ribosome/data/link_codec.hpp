#pragma once

// VINC Link 02, Codec 1. This header is emitted alongside each set of codecs.
// No dependency on desktop message storage, application policy or transport.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <type_traits>

namespace vinc_link::wire::detail {
enum class Error {
    None,
    BodyLimit,
    FieldLimit,
    InvalidBool,
    Truncated,
    TrailingBytes,
    OutputTooSmall
};

struct Status {
    Error error{};
    std::string_view path{};
    std::size_t offset{};
    std::uint32_t observed{};

    constexpr explicit operator bool() const noexcept {
        return error == Error::None;
    }
};

struct Limit {
    std::string_view path;
    std::uint32_t capacity;
};

// Limits are emitted in declaration order, outermost to innermost per field.
struct Manifest {
    std::uint64_t schema;
    std::size_t max_body;
    const Limit* limits;
    std::size_t count;

    constexpr bool accepts(const Manifest& sender) const noexcept {
        if (schema != sender.schema || max_body < sender.max_body || count != sender.count) {
            return false;
        }

        for (std::size_t i = 0; i < count; ++i) {
            if (limits[i].path != sender.limits[i].path || limits[i].capacity < sender.limits[i].capacity) {
                return false;
            }
        }

        return true;
    }
};

template<class T, std::size_t N>
struct Sequence {
    std::uint32_t size{};
    std::array<T, N> values{};

    constexpr T& operator[](std::size_t index) noexcept {
        return values[index];
    }

    constexpr const T& operator[](std::size_t index) const noexcept {
        return values[index];
    }
};

// Floating point and the same-width unsigned integer must use the same byte
// order. Copy the bits into an integer, then shift explicitly on both hosts.
template<class T>
using Bits = std::conditional_t<sizeof(T) == 1, std::uint8_t,
             std::conditional_t<sizeof(T) == 2, std::uint16_t,
             std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint64_t>>>;

struct Reader {
    const std::uint8_t* input;
    std::size_t length;
    std::size_t offset{};
    Status status{};

    template<class T>
    bool scalar(T& value, std::string_view path) noexcept {
        constexpr auto width = std::is_same_v<T, bool> ? 1u : sizeof(T);
        if (length - offset < width) {
            status = {Error::Truncated, path, offset};
            return false;
        }

        if constexpr (std::is_same_v<T, bool>) {
            if (input[offset] > 1) {
                status = {Error::InvalidBool, path, offset, input[offset]};
                return false;
            }

            value = input[offset] != 0;
        } else {
            Bits<T> bits{};
            for (std::size_t i = 0; i < width; ++i) {
                bits |= static_cast<Bits<T>>(input[offset + i]) << (8 * i);
            }
            std::memcpy(&value, &bits, width);
        }
        offset += width;
        return true;
    }

    template<class T, std::size_t N>
    bool count(Sequence<T, N>& field, std::string_view path) noexcept {
        if (!scalar(field.size, path)) {
            return false;
        }

        if (field.size > N) {
            status = {Error::FieldLimit, path, offset - sizeof(field.size), field.size};
            return false;
        }

        return true;
    }
};

struct Writer {
    std::uint8_t* output;
    std::size_t capacity;
    std::size_t offset{};
    Status status{};

    template<class T>
    bool scalar(const T& value, std::string_view path) noexcept {
        constexpr auto width = std::is_same_v<T, bool> ? 1u : sizeof(T);
        if (capacity - offset < width) {
            status = {Error::OutputTooSmall, path, offset};
            return false;
        }

        if (output) {
            if constexpr (std::is_same_v<T, bool>) {
                output[offset] = value ? 1 : 0;
            } else {
                Bits<T> bits{};
                std::memcpy(&bits, &value, width);
                for (std::size_t i = 0; i < width; ++i) {
                    output[offset + i] = static_cast<std::uint8_t>(bits >> (8 * i));
                }
            }
        }
        offset += width;
        return true;
    }

    template<class T, std::size_t N>
    bool count(const Sequence<T, N>& field, std::string_view path) noexcept {
        if (field.size > N) {
            status = {Error::FieldLimit, path, offset, field.size};
            return false;
        }

        return scalar(field.size, path);
    }
};

template<class Definition>
struct Codec : Definition {
    using Value = typename Definition::Value;
    using Status = detail::Status;
    using Error = detail::Error;

    inline static constexpr Manifest manifest{Definition::schema, Definition::max_body,
                                               Definition::limits.data(), Definition::limits.size()};

    // The input value and output buffer must be disjoint and exclusively held.
    // A measurement pass leaves the destination untouched on capacity errors.
    [[nodiscard]] static Status encode(const Value& value, std::uint8_t* output,
                                       std::size_t capacity, std::size_t& written) noexcept {
        Writer measure{nullptr, output ? capacity : 0};
        if (!Definition::fields(measure, value)) {
            return measure.status;
        }

        Writer writer{output, capacity};
        if (!Definition::fields(writer, value)) {
            return writer.status;
        }

        written = writer.offset;
        return {};
    }

    [[nodiscard]] static Status decode(const std::uint8_t* input, std::size_t length,
                                       Value& value) noexcept {
        Value candidate{};
        const auto result = read(input, length, candidate);
        if (result) {
            value = candidate;
        }

        return result;
    }

    [[nodiscard]] static bool validate(const std::uint8_t* input, std::size_t length) noexcept {
        Value candidate{};
        return static_cast<bool>(read(input, length, candidate));
    }

private:
    static Status read(const std::uint8_t* input, std::size_t length, Value& candidate) noexcept {
        if (length > Definition::max_body) {
            return {Error::BodyLimit};
        }

        if (!input && length != 0) {
            return {Error::Truncated};
        }

        Reader reader{input, length};
        if (!Definition::fields(reader, candidate)) {
            return reader.status;
        }

        if (reader.offset != length) {
            return {Error::TrailingBytes, {}, reader.offset};
        }

        return {};
    }
};
}
