#include <vinc/osal/path.hpp>
#include <vinc/osal/error.hpp>
#include <cerrno>
#include <memory>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <aclapi.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vinc::osal {
namespace {
namespace fs = std::filesystem;
constexpr auto ensure = ErrorOperation::EnsurePrivateDirectory;
constexpr auto inspect = ErrorOperation::CheckPlainDirectory;

bool valid_leaf(const fs::path& path) {
    return path.is_absolute() && path.has_filename() && path.filename() != "." &&
           path.filename() != ".." && path.native().find(fs::path::value_type{}) == fs::path::string_type::npos;
}

Error directory_error(ErrorOperation operation, int value) {
    const std::error_code native(value, std::system_category());
    auto code = ErrorCode::SystemError;
    if (native == std::errc::no_such_file_or_directory) {
        code = ErrorCode::NotFound;
    } else if (native == std::errc::permission_denied) {
        code = ErrorCode::PermissionDenied;
    } else if (native == std::errc::no_space_on_device || native == std::errc::not_enough_memory ||
               native == std::errc::too_many_files_open) {
        code = ErrorCode::ResourceExhausted;
    }

    return {code, operation, native_error(native)};
}

#ifdef _WIN32
using OwnedHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

struct UserToken {
    TOKEN_USER user{};
    BYTE sid_storage[SECURITY_MAX_SID_SIZE]{};
};

Result<void> process_user(UserToken& storage) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }

    OwnedHandle token(raw, CloseHandle);
    DWORD length = 0;
    if (!GetTokenInformation(token.get(), TokenUser, &storage, sizeof(storage), &length)) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }

    return {};
}

Result<void> create_private_leaf(const fs::path& path, PSID user) {
    // Install a protected, inheritable ACL at creation. No intermediate parent
    // permissions are exposed to concurrent creators.
    struct UserAcl {
        ACL acl{};
        BYTE storage[sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    } permissions;
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeAcl(&permissions.acl, sizeof(permissions), ACL_REVISION) ||
        !AddAccessAllowedAceEx(&permissions.acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
                               FILE_ALL_ACCESS, user) ||
        !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&descriptor, user, FALSE) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, &permissions.acl, FALSE) ||
        !SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }

    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    if (!CreateDirectoryW(path.c_str(), &attributes)) {
        const auto failure = GetLastError();
        if (failure != ERROR_ALREADY_EXISTS) {
            return std::unexpected(directory_error(ensure, failure));
        }
    }

    return {};
}

Result<void> verify_private_leaf(const fs::path& path, PSID user) {
    const auto flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    const auto sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto raw = CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, sharing, nullptr,
                                 OPEN_EXISTING, flags, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }

    OwnedHandle handle(raw, CloseHandle);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(raw, FileAttributeTagInfo, &info, sizeof(info))) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }
    if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, ensure});
    }

    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto status = GetSecurityInfo(raw, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                        &owner, nullptr, &acl, nullptr, &descriptor);
    if (status != ERROR_SUCCESS) {
        return std::unexpected(directory_error(ensure, status));
    }

    std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(descriptor, &control, &revision)) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }
    if (!owner || !EqualSid(owner, user) || !(control & SE_DACL_PROTECTED) || !acl || acl->AceCount != 1) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, ensure});
    }

    void* entry = nullptr;
    if (!GetAce(acl, 0, &entry)) {
        return std::unexpected(directory_error(ensure, GetLastError()));
    }

    // GetSecurityInfo owns the ACE and its variable-length SID until LocalFree.
    const auto* header = static_cast<ACE_HEADER*>(entry);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE ||
        header->AceFlags != (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, ensure});
    }

    auto* allow = static_cast<ACCESS_ALLOWED_ACE*>(entry);
    if (!EqualSid(&allow->SidStart, user) || allow->Mask != FILE_ALL_ACCESS) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, ensure});
    }

    return {};
}
#else
Result<void> inspect_leaf(const fs::path& path, ErrorOperation operation) {
    struct stat info{};
    if (lstat(path.c_str(), &info) != 0) {
        return std::unexpected(directory_error(operation, errno));
    }

    if (!S_ISDIR(info.st_mode)) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, operation});
    }

    constexpr mode_t access_bits = S_IRWXU | S_IRWXG | S_IRWXO;
    if (operation == ensure && (info.st_uid != geteuid() || (info.st_mode & access_bits) != S_IRWXU)) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, operation});
    }

    return {};
}
#endif
}

Result<void> check_plain_directory(const fs::path& path) {
    if (!valid_leaf(path)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, inspect});
    }

#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return std::unexpected(directory_error(inspect, GetLastError()));
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return std::unexpected(Error{ErrorCode::UnsafeDirectory, inspect});
    }

    return {};
#else
    return inspect_leaf(path, inspect);
#endif
}

Result<void> ensure_private_directory(const fs::path& path) {
    if (!valid_leaf(path)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ensure});
    }

#ifdef _WIN32
    UserToken storage;
    auto loaded = process_user(storage);
    if (!loaded) {
        return loaded;
    }

    auto created = create_private_leaf(path, storage.user.User.Sid);
    if (!created) {
        return created;
    }

    return verify_private_leaf(path, storage.user.User.Sid);
#else
    // A concurrent opener must never observe permissions wider than 0700.
    if (mkdir(path.c_str(), S_IRWXU) != 0 && errno != EEXIST) {
        return std::unexpected(directory_error(ensure, errno));
    }

    return inspect_leaf(path, ensure);
#endif
}
}
