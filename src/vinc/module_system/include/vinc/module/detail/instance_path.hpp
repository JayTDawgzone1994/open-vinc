#pragma once
#include <vinc/module/error.hpp>
#include <vinc/osal/error.hpp>
#include <cstdlib>
#include <filesystem>

namespace vinc::detail {
// Shared by central and its supervised local services. The caller verifies
// each private directory before publishing or consuming state beneath it.
inline Result<std::filesystem::path> instance_state_root() {
    using module_system::ErrorCode;
    using module_system::ErrorOperation;
#ifdef _WIN32
    std::error_code error;
    auto directory = std::filesystem::temp_directory_path(error);
    if (error) {
        return std::unexpected(Error{ErrorCode::InstanceStorageFailed, ErrorOperation::OpenInstance,
                                     osal::native_error(error)});
    }

    return directory / "open-vinc-state";
#else
    // HOME is an OS-native pathname, not an encoded wire string.
    const auto* home = std::getenv("HOME");
    if (!home || !std::filesystem::path(home).is_absolute()) {
        return std::unexpected(Error{ErrorCode::InstanceStorageFailed, ErrorOperation::OpenInstance});
    }

    return std::filesystem::path(home) / ".open-vinc-state";
#endif
}
}
