#include <vinc/module/detail/instance.hpp>
#include <vinc/module/error.hpp>
#include <vinc/config.hpp>
#include <vinc/osal/random.hpp>
#include <vinc/osal/shared_memory.hpp>
#include <vinc/osal/notification.hpp>
#include <array>
#include <vinc/osal/path.hpp>
#include <cstdio>
#include <vector>
#include <cstdlib>

namespace vinc::detail {
#ifdef VINC_INSTANCE_JOURNAL_TESTING
// Defined only in the isolated worker. No gate is compiled into the Manager.
void journal_test_gate(std::string_view phase, const std::filesystem::path& path);
#endif
namespace {
using module_system::ErrorCode;
using module_system::ErrorOperation;
namespace fs = std::filesystem;
// Journal encoding limits, also validated by vinc_add_app(INSTANCE_NAME).
constexpr std::size_t maximum_instance_name_bytes = 48;
constexpr std::size_t epoch_digits = 12;
constexpr std::size_t sequence_digits = 11;
constexpr std::size_t resource_name_bytes = 1 + epoch_digits + sequence_digits;
constexpr char hex[] = "0123456789abcdef";

Error storage_error(const std::error_code& native, ErrorOperation operation) {
    return Error{ErrorCode::InstanceStorageFailed, operation, osal::native_error(native)};
}

bool valid_name(std::string_view name) {
    if (name.empty() || name.size() > maximum_instance_name_bytes) {
        return false;
    }
    for (const auto ch : name) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
            return false;
        }
    }
    return true;
}

bool hex_string(std::string_view text) {
    for (const auto ch : text) {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            return false;
        }
    }
    return true;
}

Result<void> private_directory(const fs::path& path) {
    auto result = osal::ensure_private_directory(path);
    if (!result) {
        const auto code = result.error().is(osal::ErrorCode::UnsafeDirectory)
                              ? ErrorCode::InvalidInstanceJournal
                              : ErrorCode::InstanceStorageFailed;
        return std::unexpected(wrap_error(code, ErrorOperation::OpenInstance, result.error()));
    }

    return {};
}

Error invalid_journal() {
    return {ErrorCode::InvalidInstanceJournal, ErrorOperation::CleanInstance};
}

Result<void> verify_directory(const fs::path& path, bool require_empty) {
    auto checked = osal::check_plain_directory(path);
    if (!checked) {
        const bool malformed = checked.error().is(osal::ErrorCode::UnsafeDirectory) ||
                               checked.error().is(osal::ErrorCode::NotFound);
        const auto code = malformed ? ErrorCode::InvalidInstanceJournal : ErrorCode::InstanceStorageFailed;
        return std::unexpected(wrap_error(code, ErrorOperation::CleanInstance, checked.error()));
    }

    if (require_empty && !fs::is_empty(path)) {
        return std::unexpected(invalid_journal());
    }

    return {};
}

// The only global lookup during recovery is the exact prefix claimed by an
// App-local journal. A missing, ambiguous or foreign marker cannot grant ownership.
Result<void> verify_owner(const fs::path& prefix, const fs::path& app) {
    auto checked = verify_directory(prefix, false);
    if (!checked) {
        return checked;
    }

    fs::directory_iterator marker(prefix);
    const fs::directory_iterator end;
    if (marker == end || marker->path().filename() != app) {
        return std::unexpected(invalid_journal());
    }

    auto owned = verify_directory(marker->path(), true);
    if (!owned) {
        return owned;
    }

    if (++marker != end) {
        return std::unexpected(invalid_journal());
    }

    return {};
}

bool valid_resource(std::string_view name, std::string_view epoch) {
    return name.size() == resource_name_bytes && (name.front() == 'r' || name.front() == 'n') &&
           name.substr(1, epoch_digits) == epoch && hex_string(name.substr(1 + epoch_digits));
}

Result<void> create_record(const fs::path& path, ErrorOperation operation) {
    std::error_code error;
    if (!fs::create_directory(path, error)) {
        if (error) {
            return std::unexpected(storage_error(error, operation));
        }

        return std::unexpected(Error{ErrorCode::InvalidInstanceJournal, operation});
    }

    return {};
}

Result<void> remove_record(const fs::path& path) {
    std::error_code error;
    fs::remove(path, error); // Deliberately nonrecursive: unexpected contents fail closed.
    if (error) {
        return std::unexpected(storage_error(error, ErrorOperation::CleanInstance));
    }
    return {};
}

Result<void> clean_epoch(const fs::path& path, const fs::path& prefix, const fs::path& app) {
    auto epoch = osal::path_to_utf8(path.filename());
    if (!epoch || epoch->size() != epoch_digits || !hex_string(*epoch)) {
        return std::unexpected(invalid_journal());
    }

    auto directory = verify_directory(path, false);
    if (!directory) {
        return directory;
    }

    auto owner = verify_owner(prefix / *epoch, app);
    if (!owner) {
        return owner;
    }

    // Stop before the first native unlink if any record in this epoch is invalid.
    std::vector<fs::path> records;
    for (const auto& entry : fs::directory_iterator(path)) {
        auto name = osal::path_to_utf8(entry.path().filename());
        if (records.size() >= config::instance_resource_limit || !name || !valid_resource(*name, *epoch)) {
            return std::unexpected(invalid_journal());
        }

        auto record = verify_directory(entry.path(), true);
        if (!record) {
            return record;
        }

        records.push_back(entry.path());
    }

    for (const auto& record : records) {
#ifndef _WIN32
        const auto name = record.filename().string();
        auto unlinked = name.front() == 'n' ? osal::NotificationReceiver::unlink_name(name)
                                           : osal::SharedMemory::unlink_name(name);
        if (!unlinked && !unlinked.error().is(osal::ErrorCode::NotFound)) {
            return std::unexpected(wrap_error(ErrorCode::CleanupFailed, ErrorOperation::CleanInstance,
                                               unlinked.error()));
        }
#endif
        // Windows names follow handle lifetime; never reopen or mutate old mappings.
        auto removed = remove_record(record);
        if (!removed) {
            return removed;
        }
#ifdef VINC_INSTANCE_JOURNAL_TESTING
        journal_test_gate("record-retired", record);
#endif
    }
    return remove_record(path);
}
}

Result<void> Instance::prepare_directory() {
    std::error_code error;
#ifdef _WIN32
    root_ = fs::temp_directory_path(error) / "open-vinc-state";
#else
    // HOME is an OS-native pathname, not an encoded wire string. A per-user
    // directory avoids sharing /tmp ownership between unrelated user accounts.
    const char* home_directory = std::getenv("HOME");
    if (!home_directory || !fs::path(home_directory).is_absolute()) {
        return std::unexpected(Error{ErrorCode::InstanceStorageFailed, ErrorOperation::OpenInstance});
    }
    root_ = fs::path(home_directory) / ".open-vinc-state";
#endif
    if (error) {
        return std::unexpected(storage_error(error, ErrorOperation::OpenInstance));
    }
    auto root = private_directory(root_);
    if (!root) {
        return root;
    }

#ifdef VINC_INSTANCE_JOURNAL_TESTING
    journal_test_gate("root-ready", root_);
#endif
    auto instances = private_directory(root_ / "instances");
    if (!instances) {
        return instances;
    }

    auto prefixes = private_directory(root_ / "epochs");
    if (!prefixes) {
        return prefixes;
    }

    journal_root_ = root_ / "journals" / ("app-" + name_);
    return private_directory(root_ / "journals");
}

Result<void> Instance::acquire_instance() {
    const auto path = root_ / "instances" / ("app-" + name_ + ".lock");
    auto file = osal::FileLock::create(path);
    if (!file && file.error().is(osal::ErrorCode::AlreadyExists)) {
        file = osal::FileLock::open(path);
    }
    if (!file) {
        return std::unexpected(wrap_error(ErrorCode::InstanceStorageFailed, ErrorOperation::OpenInstance,
                                           file.error()));
    }
    file_ = std::move(*file);
    auto locked = file_.try_lock();
    if (!locked) {
        const auto code = locked.error().is(osal::ErrorCode::WouldBlock)
                            ? ErrorCode::InstanceRunning : ErrorCode::InstanceStorageFailed;
        return std::unexpected(wrap_error(code, ErrorOperation::OpenInstance, locked.error()));
    }
    guard_.emplace(std::move(*locked));
    return {};
}

Result<void> Instance::clean_previous() {
    // Only this App's lock holder can modify its journals. Collect paths before
    // removing entries so iteration never depends on directory mutation rules.
    std::vector<fs::path> previous;
    for (const auto& entry : fs::directory_iterator(journal_root_)) {
        previous.push_back(entry.path());
    }

    for (const auto& journal : previous) {
        auto cleaned = clean_epoch(journal, root_ / "epochs", journal_root_.filename());
        if (!cleaned) {
            return cleaned;
        }
    }

    return {};
}

Result<void> Instance::create_epoch() {
    // Globally reserve the prefix in this state directory, including across Vinc
    // names. No cooperating instance can allocate the same live resource names.
    for (std::size_t attempt = 0; attempt < config::instance_name_attempts; ++attempt) {
        std::array<std::byte, epoch_digits / 2> random;
        auto generated = osal::random_bytes(random);
        if (!generated) {
            return std::unexpected(wrap_error(ErrorCode::InstanceStorageFailed, ErrorOperation::OpenInstance,
                                               generated.error()));
        }
        std::string candidate;
        for (const auto byte : random) {
            const auto value = std::to_integer<unsigned>(byte);
            candidate += hex[value >> 4];
            candidate += hex[value & 15];
        }
        const auto path = root_ / "epochs" / candidate;
        std::error_code error;
        if (!fs::create_directory(path, error)) {
            if (error) {
                return std::unexpected(storage_error(error, ErrorOperation::OpenInstance));
            }
            continue;
        }
#ifdef VINC_INSTANCE_JOURNAL_TESTING
        journal_test_gate("prefix-reserved", path);
#endif
        // Never release a prefix, even on partial admission. The immutable
        // marker precedes the journal, which precedes any native resource.
        auto marker = create_record(path / journal_root_.filename(), ErrorOperation::OpenInstance);
        if (!marker) {
            return marker;
        }

#ifdef VINC_INSTANCE_JOURNAL_TESTING
        journal_test_gate("owner-marked", path);
#endif
        const auto journal = journal_root_ / candidate;
        auto created = create_record(journal, ErrorOperation::OpenInstance);
        if (!created) {
            return created;
        }

        epoch_ = std::move(candidate);
        epoch_path_ = journal;
        return {};
    }
    return std::unexpected(Error{ErrorCode::ResourceExhausted, ErrorOperation::OpenInstance});
}

Result<std::shared_ptr<Instance>> Instance::create(std::string name) {
    if (!valid_name(name)) {
        return std::unexpected(Error{ErrorCode::InvalidName, ErrorOperation::OpenInstance});
    }
    auto instance = std::shared_ptr<Instance>(new Instance());
    instance->name_ = std::move(name);
    // Admission precedes the logging service. Keep the offending App and
    // directory available on stderr without embedding paths in wire errors.
    auto failure = [&](const Error& error, const fs::path& path) {
        auto text = osal::path_to_utf8(path);
        std::fprintf(stderr, "Instance %s [%s] %s\n", instance->name_.c_str(),
                     text ? text->c_str() : "<invalid path>", error_to_string(error).c_str());
        return std::unexpected(error);
    };

    auto directory = instance->prepare_directory();
    if (!directory) {
        return failure(directory.error(), instance->root_);
    }

    auto acquired = instance->acquire_instance();
    if (!acquired) {
        if (acquired.error().is(ErrorCode::InstanceRunning)) {
            return std::unexpected(acquired.error());
        }

        return failure(acquired.error(), instance->root_ / "instances");
    }

    auto journals = private_directory(instance->journal_root_);
    if (!journals) {
        return failure(journals.error(), instance->journal_root_);
    }

    try {
        auto cleaned = instance->clean_previous();
        if (!cleaned) {
            return failure(cleaned.error(), instance->journal_root_);
        }
    } catch (const fs::filesystem_error& error) {
        // Enumeration and emptiness checks can fail after the iterator opens.
        return failure(storage_error(error.code(), ErrorOperation::CleanInstance), error.path1());
    }

    auto epoch = instance->create_epoch();
    if (!epoch) {
        return failure(epoch.error(), instance->journal_root_);
    }

    return instance;
}

Instance::~Instance() = default; // Retain unretired records for the next admitted central.

Result<std::string> Instance::reserve() {
    return reserve_kind('r');
}

Result<std::string> Instance::reserve_notification() {
    return reserve_kind('n');
}

Result<std::string> Instance::reserve_kind(char kind) {
    std::lock_guard lock(mutex_);
    constexpr auto maximum_sequence = (std::uint64_t{1} << (sequence_digits * 4)) - 1;
    if (recorded_ >= config::instance_resource_limit || next_ > maximum_sequence) {
        return std::unexpected(Error{ErrorCode::CapacityExceeded, ErrorOperation::RecordResource});
    }
    std::string name(1, kind);
    name += epoch_;
    auto sequence = std::uint64_t(next_++);
    std::array<char, sequence_digits> suffix{};
    for (std::size_t digit = suffix.size(); digit > 0; --digit) {
        suffix[digit - 1] = hex[sequence & 15];
        sequence >>= 4;
    }
    name.append(suffix.data(), suffix.size());
    auto created = create_record(epoch_path_ / name, ErrorOperation::RecordResource);
    if (!created) {
        return std::unexpected(created.error());
    }

    ++recorded_;
    return name;
}

Result<void> Instance::retire(std::string_view name) {
    if (!valid_resource(name, epoch_)) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, ErrorOperation::CleanInstance});
    }
    std::lock_guard lock(mutex_);
    std::error_code error;
    const bool removed = fs::remove(epoch_path_ / name, error);
    if (error) {
        return std::unexpected(storage_error(error, ErrorOperation::CleanInstance));
    }
    if (removed) {
        --recorded_;
    }
    return {};
}

const std::string& Instance::name() const noexcept {
    return name_;
}

const std::filesystem::path& Instance::journal() const noexcept {
    return epoch_path_;
}
}
