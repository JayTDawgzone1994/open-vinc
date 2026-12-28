#pragma once
#include <vinc/module/module_info.hpp>
#include <vinc/module/detail/health_record.hpp>
#include <vinc/module/detail/notification_protocol.hpp>
#include <vinc/module/error.hpp>
#include <vinc/control/protocol.hpp>
#include <vinc/owner_id.hpp>

namespace vinc::detail {
inline constexpr std::uint32_t module_query_version = 3;
inline constexpr std::uint32_t modules_per_page = 8;
inline constexpr std::size_t query_name_bytes = 256;

inline Result<control::Bytes> encode_modules(const ModulePage& page) {
    if (page.modules.size() > modules_per_page) {
        return std::unexpected(module_protocol_error());
    }
    control::Bytes bytes;
    control::put_u32(bytes, module_query_version);
    control::put_u32(bytes, static_cast<std::uint32_t>(page.modules.size()));
    for (const auto& module : page.modules) {
        control::put_u64(bytes, module.mid);
        auto name = control::put_string(bytes, module.name);
        if (!name) {
            return std::unexpected(wrap_error(module_system::ErrorCode::Protocol,
                module_system::ErrorOperation::ListModules, name.error()));
        }

        auto type = control::put_string(bytes, module.module_type);
        if (!type) {
            return std::unexpected(wrap_error(module_system::ErrorCode::Protocol,
                module_system::ErrorOperation::ListModules, type.error()));
        }

        control::put_u32(bytes, static_cast<std::uint32_t>(module.state));
        encode_notifications(bytes, module.notifications);
        control::put_u32(bytes, static_cast<std::uint32_t>(module.health.level));
        control::put_u64(bytes, module.health.revision);
        control::put_u64(bytes, module.health.changed_at_ns);
        auto reason = control::put_string(bytes, module.health.reason());
        if (!reason) {
            return std::unexpected(module_protocol_error());
        }
    }
    control::put_u64(bytes, page.next);
    if (bytes.size() + result_tag_bytes > control::max_payload) {
        return std::unexpected(Error{module_system::ErrorCode::CapacityExceeded,
                                     module_system::ErrorOperation::ListModules});
    }
    return bytes;
}

inline Result<control::Bytes> encode_module_page(ModulePage page) {
    // A custom maximum error depth plus full health reasons can exceed
    // 16 KiB. Drop whole rows and resume after the last transmitted MID.
    auto encoded = encode_modules(page);
    while (!encoded && encoded.error().is(module_system::ErrorCode::CapacityExceeded) &&
           page.modules.size() > 1) {
        page.modules.pop_back();
        page.next = page.modules.back().mid;
        encoded = encode_modules(page);
    }
    return encoded;
}

inline Result<ModulePage> decode_modules(std::span<const std::byte> bytes, MID after) {
    using module_system::ErrorCode;
    using module_system::ErrorOperation;
    control::Reader reader(bytes);
    const auto version = reader.u32();
    const auto count = reader.u32();
    if (version != module_query_version || count > modules_per_page) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListModules});
    }

    ModulePage page;
    auto previous = after;
    for (std::uint32_t index = 0; index < count; ++index) {
        ModuleInfo module;
        module.mid = reader.u64();
        module.name = reader.string();
        module.module_type = reader.string();
        const auto state = reader.u32();
        const auto valid_name = [](const std::string& name) {
            return name.size() <= query_name_bytes && name.find('\0') == std::string::npos;
        };
        if (module.mid <= previous || module.mid >= central_owner ||
            !valid_name(module.name) || module.module_type.empty() || !valid_name(module.module_type) ||
            state > static_cast<std::uint32_t>(ModuleState::Failed)) {
            return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListModules});
        }

        module.state = static_cast<ModuleState>(state);
        auto notifications = decode_notifications(reader);
        if (!notifications) {
            return std::unexpected(notifications.error());
        }
        module.notifications = *notifications;
        auto& health = module.health;
        health.level = static_cast<Health>(reader.u32());
        health.revision = reader.u64();
        health.changed_at_ns = reader.u64();
        const auto reason = reader.string();
        if (!valid_health(health.level, reason) ||
            (!health.revision && (health.level != Health::Unknown || health.changed_at_ns || !reason.empty()))) {
            return std::unexpected(module_protocol_error());
        }
        std::copy(reason.begin(), reason.end(), health.text.begin());
        health.length = static_cast<std::uint32_t>(reason.size());
        previous = module.mid;
        page.modules.push_back(std::move(module));
    }
    page.next = reader.u64();
    if (!reader.done() || (page.next != 0 && (count == 0 || page.next != previous))) {
        return std::unexpected(Error{ErrorCode::Protocol, ErrorOperation::ListModules});
    }

    return page;
}
}
