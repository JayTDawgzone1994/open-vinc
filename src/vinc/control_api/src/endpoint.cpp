#include <vinc/control_api/detail/endpoint.hpp>
#include <vinc/detail/instance_name.hpp>
#include <vinc/module/detail/instance_path.hpp>
#include <vinc/osal/path.hpp>
#include <vinc/osal/random.hpp>
#include <array>
#include <fstream>

namespace vinc::control_api {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t token_bytes = 12;
constexpr std::string_view digits = "0123456789abcdef";
constexpr auto cleanup = ErrorOperation::Retire;
constexpr auto publish = ErrorOperation::Announce;

Error storage_error(std::error_code error, ErrorOperation operation) {
    return {ErrorCode::StorageFailed, operation, osal::native_error(error)};
}

Result<bool> has_directory(const fs::path& path) {
    auto found = osal::check_plain_directory(path);
    if (!found && found.error().is(osal::ErrorCode::NotFound)) {
        return false;
    }
    if (!found) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, cleanup, found.error()));
    }

    return true;
}

Result<void> ensure_directory(const fs::path& path) {
    auto ready = osal::ensure_private_directory(path);
    if (!ready) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, publish, ready.error()));
    }

    return {};
}

Result<osal::FileLockGuard> claim(const fs::path& root, const std::string& stem) {
    // instances is the App admission directory. As with its admission file,
    // never unlink a lock path that a different waiter may still have open.
    const auto path = root / "instances" / (stem + ".control.lock");
    auto file = osal::FileLock::create(path);
    if (!file && file.error().is(osal::ErrorCode::AlreadyExists)) {
        file = osal::FileLock::open(path);
    }
    if (!file) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, publish, file.error()));
    }

    auto guard = file->try_lock();
    if (!guard) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, publish, guard.error()));
    }

    return guard;
}

Result<void> remove_leaf(const fs::path& path) {
    // remove does not follow links. A Windows local socket is itself a
    // reparse point and cannot be tested with exists() before removal.
    std::error_code error;
    fs::remove(path, error);
    if (error) {
        return std::unexpected(storage_error(error, cleanup));
    }

    return {};
}

// An App-local claim points to a short directory under control. Never read
// an endpoint path from the public JSON to decide what files can be removed.
Result<void> release_socket(const fs::path& directory, const std::string& stem,
                            const std::string& token) {
    if (token.size() != token_bytes * 2 || token.find_first_not_of(digits) != std::string::npos) {
        return std::unexpected(Error{ErrorCode::InvalidIdentity, cleanup});
    }

    const auto socket_dir = directory / ("s" + token);
    auto present = has_directory(socket_dir);
    if (!present) {
        return std::unexpected(present.error());
    }
    if (!*present) {
        return {};
    }

    auto owner = has_directory(socket_dir / stem);
    if (!owner) {
        return std::unexpected(owner.error());
    }
    if (*owner) {
        auto removed = remove_leaf(socket_dir / "s");
        if (!removed) {
            return removed;
        }

        auto cleared = remove_leaf(socket_dir / stem);
        if (!cleared) {
            return cleared;
        }
    }

    // A crash before the owner marker or after its removal can leave an
    // empty directory. A foreign owner is protected by nonrecursive removal.
    return remove_leaf(socket_dir);
}

Result<void> cleanup_claim(const fs::path& directory, const std::string& stem) {
    for (const auto* extension : {".json", ".tmp"}) {
        auto removed = remove_leaf(directory / (stem + extension));
        if (!removed) {
            return removed;
        }
    }

    const auto records = directory / (stem + ".lease");
    auto present = has_directory(records);
    if (!present) {
        return std::unexpected(present.error());
    }
    if (!*present) {
        return {};
    }

    std::error_code error;
    fs::directory_iterator marker(records, error);
    if (error) {
        return std::unexpected(storage_error(error, cleanup));
    }
    if (marker != fs::directory_iterator{}) {
        auto token = osal::path_to_utf8(marker->path().filename());
        if (!token) {
            return std::unexpected(wrap_error(ErrorCode::InvalidIdentity, cleanup, token.error()));
        }

        marker = {};
        auto released = release_socket(directory, stem, *token);
        if (!released) {
            return released;
        }

        auto removed = remove_leaf(records / *token);
        if (!removed) {
            return removed;
        }
    }

    return remove_leaf(records);
}

Result<std::string> reserve_socket(const fs::path& directory, const std::string& stem) {
    std::array<std::byte, token_bytes> random{};
    auto generated = osal::random_bytes(random);
    if (!generated) {
        return std::unexpected(wrap_error(ErrorCode::ResourceExhausted, publish, generated.error()));
    }

    std::string token;
    for (const auto byte : random) {
        token += digits[std::to_integer<unsigned>(byte) >> 4];
        token += digits[std::to_integer<unsigned>(byte) & 15];
    }

    const auto socket_dir = directory / ("s" + token);
    const auto records = directory / (stem + ".lease");
    // Record the random name before claiming its directory. If creation
    // collides, no owner marker for this App exists there.
    for (const auto& path : {records, records / token, socket_dir, socket_dir / stem}) {
        std::error_code error;
        if (!fs::create_directory(path, error)) {
            return std::unexpected(storage_error(error, publish));
        }
    }

    auto endpoint = osal::path_to_utf8(socket_dir / "s");
    if (!endpoint) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, publish, endpoint.error()));
    }

    return endpoint;
}
}

Result<void> retire_endpoint(std::string_view app_name) {
    if (!vinc::detail::valid_instance_name(app_name)) {
        return std::unexpected(Error{ErrorCode::InvalidIdentity, cleanup});
    }

    auto root = vinc::detail::instance_state_root();
    if (!root) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, cleanup, root.error()));
    }

    // A disabled App with no prior endpoint must leave no new state.
    const auto directory = *root / "control";
    for (const auto& path : {*root, directory}) {
        auto found = has_directory(path);
        if (!found) {
            return std::unexpected(found.error());
        }
        if (!*found) {
            return {};
        }

        auto verified = ensure_directory(path);
        if (!verified) {
            return verified;
        }
    }

    const auto stem = "app-" + std::string(app_name);
    // A disabled App may share the parent directory with an enabled App.
    // Don't create a lock file for an App with no announcement or claim.
    bool existing = false;
    for (const auto* suffix : {".lease", ".tmp", ".json"}) {
        std::error_code error;
        auto status = fs::symlink_status(directory / (stem + suffix), error);
        if (error && error != std::errc::no_such_file_or_directory) {
            return std::unexpected(storage_error(error, cleanup));
        }
        if (fs::exists(status)) {
            existing = true;
            break;
        }
    }
    if (!existing) {
        return {};
    }

    auto safe_locks = ensure_directory(*root / "instances");
    if (!safe_locks) {
        return safe_locks;
    }

    auto guarded = claim(*root, stem);
    if (!guarded) {
        return std::unexpected(guarded.error());
    }

    return cleanup_claim(directory, stem);
}

detail::EndpointLease::~EndpointLease() {
    (void)retire();
}

Result<std::string> detail::EndpointLease::reserve(std::string_view app_name) {
    if (guard_ || !vinc::detail::valid_instance_name(app_name)) {
        return std::unexpected(Error{ErrorCode::InvalidIdentity, ErrorOperation::Start});
    }

    auto root = vinc::detail::instance_state_root();
    if (!root) {
        return std::unexpected(wrap_error(ErrorCode::StorageFailed, ErrorOperation::Start, root.error()));
    }

    directory_ = *root / "control";
    stem_ = "app-" + std::string(app_name);
    for (const auto& path : {*root, *root / "instances", directory_}) {
        auto ready = ensure_directory(path);
        if (!ready) {
            return std::unexpected(ready.error());
        }
    }

    auto acquired = claim(*root, stem_);
    if (!acquired) {
        return std::unexpected(acquired.error());
    }

    auto cleaned = cleanup_claim(directory_, stem_);
    if (!cleaned) {
        return std::unexpected(cleaned.error());
    }

    guard_ = std::move(*acquired);
    return reserve_socket(directory_, stem_);
}

Result<void> detail::EndpointLease::publish(std::string_view json) {
    if (!guard_) {
        return std::unexpected(Error{ErrorCode::InvalidIdentity, ErrorOperation::Announce});
    }

    const auto temporary = directory_ / (stem_ + ".tmp");
    std::ofstream output(temporary, std::ios::binary);
    output.write(json.data(), static_cast<std::streamsize>(json.size()));
    output.close();
    if (!output) {
        return std::unexpected(Error{ErrorCode::StorageFailed, ErrorOperation::Announce});
    }

    std::error_code error;
    fs::rename(temporary, directory_ / (stem_ + ".json"), error);
    if (error) {
        return std::unexpected(storage_error(error, ErrorOperation::Announce));
    }

    return {};
}

Result<void> detail::EndpointLease::retire() {
    if (!guard_) {
        return {};
    }

    auto result = cleanup_claim(directory_, stem_);
    guard_ = {};
    return result;
}
}
