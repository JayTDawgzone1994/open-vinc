#include <ribosome/link_codec.hpp>
#include <link_codec_source.hpp>

#include <algorithm>
#include <charconv>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace vinc::ribosome_link {
namespace {
// Link 02 reserves the header, source sequence and CRC in every DATA frame.
constexpr std::size_t max_body_bytes = 1024 - 32 - 8 - 4;
constexpr std::size_t count_bytes = 4;
// Empty records have zero wire width. Bound their expansion and iteration too.
constexpr std::size_t max_expanded_fields = 4096;

using Index = std::map<std::string, const MessageInfo*>;
using Limits = std::map<std::string, std::uint32_t>;

std::map<std::string, Limits> parse_limits(const std::string& text, const Index& index) {
    std::map<std::string, Limits> roots;
    std::istringstream lines(text);
    std::string line;
    std::string root;
    while (std::getline(lines, line)) {
        line.resize(std::min(line.size(), line.find('#')));
        const auto start = line.find_first_not_of(" \t\r");
        if (start == std::string::npos) {
            continue;
        }

        line = line.substr(start, line.find_last_not_of(" \t\r") - start + 1);
        if (line.front() == '[' && line.back() == ']') {
            root = line.substr(1, line.size() - 2);
            if (!index.contains(root) || !roots.try_emplace(root).second) {
                throw std::runtime_error("Unknown or duplicate Link root: " + root);
            }

            continue;
        }

        const auto separator = line.find('=');
        if (root.empty() || separator == std::string::npos) {
            throw std::runtime_error("Expected [Message] then field.path=capacity: " + line);
        }

        const auto path = root + "." + line.substr(0, separator);
        const auto* end = line.data() + line.size();
        std::uint32_t count{};
        const auto parsed = std::from_chars(line.data() + separator + 1, end, count);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !roots.at(root).emplace(path, count).second) {
            throw std::runtime_error("Invalid or duplicate Link capacity: " + path);
        }
    }

    if (roots.empty()) {
        throw std::runtime_error("No Link roots selected");
    }

    return roots;
}

struct Layout {
    std::string type;
    std::size_t bytes{};
    std::size_t slots{};
};

std::size_t scalar_bytes(const std::string& type) {
    static const std::map<std::string, std::size_t> widths{
        {"bool", 1}, {"float", 4}, {"double", 8},
        {"std::int8_t", 1}, {"std::uint8_t", 1},
        {"std::int16_t", 2}, {"std::uint16_t", 2},
        {"std::int32_t", 4}, {"std::uint32_t", 4},
        {"std::int64_t", 8}, {"std::uint64_t", 8}
    };
    return widths.at(type);
}

// A repeated child type may have different capacities at each occurrence.
// Generate one local record per field path and a single traversal shared by
// reader, writer and size preflight. Never infer capacities from a type name.
class Emitter {
public:
    Emitter(const Index& index, Limits limits) : index_(index), pending_(std::move(limits)) {}

    std::string header(const MessageInfo& message) {
        const auto layout = record(message, message.name);
        if (!pending_.empty()) {
            throw std::runtime_error("Unrecognized Link capacity: " + pending_.begin()->first);
        }

        std::ostringstream output;
        output << "#pragma once\n#include \"codec-1.hpp\"\n\n"
               << "namespace vinc_link::wire {\n"
               << "struct ribosome_" << message.name << " {\n"
               << "    static constexpr std::uint64_t schema = " << message.hash << "ULL;\n"
               << "    static constexpr std::size_t max_body = " << layout.bytes << ";\n"
               << "    static constexpr std::array<detail::Limit, " << limits_.size() << "> limits{{\n";
        for (const auto& [path, count] : limits_) {
            output << "        {\"" << path << "\", " << count << "},\n";
        }
        output << "    }};\n\n" << records_.str()
               << "    using Value = " << layout.type << ";\n\n"
               << "    template<class Archive, class Record>\n"
               << "    static bool fields(Archive& archive, Record& value) noexcept {\n"
               << "        return visit_" << layout.type << "(archive, value);\n"
               << "    }\n};\n\n"
               << "using " << message.name << " = detail::Codec<ribosome_" << message.name << ">;\n"
               << "}\n";
        return output.str();
    }

private:
    std::uint32_t capacity(const std::string& path) {
        const auto found = pending_.find(path);
        if (found == pending_.end()) {
            throw std::runtime_error("Missing Link capacity: " + path);
        }

        const auto count = found->second;
        limits_.emplace_back(path, count);
        pending_.erase(found);
        return count;
    }

    Layout record(const MessageInfo& message, const std::string& path) {
        Layout layout{"ribosome_Record" + std::to_string(record_id_++), 0, 1};
        std::ostringstream members;
        std::ostringstream visit;
        for (const auto& field : message.variables) {
            if (++fields_ > max_expanded_fields) {
                throw std::runtime_error("Too many expanded Link declarations: " + path);
            }

            const auto is_string = field.type == "message::MessageString";
            if (field.constant) {
                const auto type = is_string ? "std::string_view" : field.type;
                members << "        static constexpr " << type << " " << field.name
                        << " = " << *field.constant << ";\n";
                continue;
            }

            const auto member_path = path + "." + field.name;
            const auto member = emit_field(field, member_path, visit);
            if (member.bytes > max_body_bytes - layout.bytes) {
                throw std::runtime_error("Link body exceeds 980 bytes at " + member_path);
            }

            if (member.slots > max_expanded_fields - layout.slots) {
                throw std::runtime_error("Too many expanded Link values at " + member_path);
            }

            layout.bytes += member.bytes;
            layout.slots += member.slots;
            members << "        " << member.type << " " << field.name << "{};\n";
        }

        records_ << "    struct " << layout.type << " {\n" << members.str()
                 << "    };\n\n"
                 << "    template<class Archive, class Record>\n"
                 << "    static bool visit_" << layout.type << "([[maybe_unused]] Archive& archive,\n"
                 << "            [[maybe_unused]] Record& value) noexcept {\n"
                 << visit.str() << "        return true;\n    }\n\n";
        return layout;
    }

    Layout emit_field(const VariableInfo& field, std::string path, std::ostream& visit) {
        const bool is_string = field.type == "message::MessageString";
        const auto dimensions = field.dimensions + (is_string ? 1u : 0u);
        std::string indent(8, ' ');
        std::string expression = "value." + field.name;
        std::vector<std::uint32_t> counts;
        for (unsigned i = 0; i < dimensions; ++i) {
            counts.push_back(capacity(path));
            const auto counter = "index" + std::to_string(i);
            const auto element = "element" + std::to_string(i);
            visit << indent << "if (!archive.count(" << expression << ", \"" << path << "\")) {\n"
                  << indent << "    return false;\n"
                  << indent << "}\n\n"
                  << indent << "for (std::size_t " << counter << " = 0; " << counter << " < "
                  << expression << ".size; ++" << counter << ") {\n";
            indent += "    ";
            visit << indent << "auto& " << element << " = " << expression << "[" << counter << "];\n";
            expression = element;
            path += "[]";
        }

        Layout item;
        if (field.builtin) {
            item.type = is_string ? "std::uint8_t" : field.type;
            item.bytes = scalar_bytes(item.type);
            item.slots = 1;
            if (item.type == "float" || item.type == "double") {
                visit << indent << "static_assert(sizeof(" << item.type << ") == " << item.bytes
                      << " && std::numeric_limits<" << item.type << ">::is_iec559);\n";
            }

            visit << indent << "if (!archive.scalar(" << expression << ", \"" << path << "\")) {\n";
        } else {
            item = record(*index_.at(field.type), path);
            visit << indent << "if (!visit_" << item.type << "(archive, " << expression << ")) {\n";
        }

        visit << indent << "    return false;\n" << indent << "}\n";
        for (auto it = counts.rbegin(); it != counts.rend(); ++it) {
            indent.resize(indent.size() - 4);
            visit << indent << "}\n";
            path.resize(path.size() - 2);

            // Check before multiplying. A u32 count can overflow even on a host
            // with size_t wider than the target, especially across dimensions.
            if (item.bytes && *it > (max_body_bytes - count_bytes) / item.bytes) {
                throw std::runtime_error("Link body exceeds 980 bytes at " + path);
            }

            if (*it > (max_expanded_fields - 1) / item.slots) {
                throw std::runtime_error("Too many expanded Link values at " + path);
            }

            item.bytes = count_bytes + *it * item.bytes;
            item.slots = 1 + *it * item.slots;
            item.type = "detail::Sequence<" + item.type + ", " + std::to_string(*it) + ">";
        }
        visit << '\n';
        return item;
    }

    const Index& index_;
    Limits pending_;
    std::vector<std::pair<std::string, std::uint32_t>> limits_;
    std::ostringstream records_;
    std::size_t record_id_{};
    std::size_t fields_{};
};
}

std::map<std::string, std::string> generate(const std::vector<MessageInfo>& messages,
                                            const std::string& capacities) {
    Index index;
    for (const auto& message : messages) {
        index.emplace(message.name, &message);
    }

    std::map<std::string, std::string> headers;
    headers.emplace("codec-1.hpp", support);
    for (auto& [root, limits] : parse_limits(capacities, index)) {
        Emitter emitter(index, std::move(limits));
        headers.emplace(root + ".hpp", emitter.header(*index.at(root)));
    }

    return headers;
}
}
