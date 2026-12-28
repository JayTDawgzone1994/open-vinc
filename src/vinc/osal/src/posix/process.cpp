#include <vinc/osal/detail/native_error.hpp>
// POSIX process backend using posix_spawn and waitpid for OSAL-owned children.
// Native readiness wakes the observer; waitpid remains the authority for the final exit result.

#include <vinc/osal/detail/posix/platform.hpp>
#include <vinc/osal/detail/process_pipe_native.hpp>
#include <vinc/osal/detail/posix/resource_guard.hpp>

#include <cerrno>
#include <cstdlib>
#include <csignal>
#include <fcntl.h>
#include <map>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(VINC_OSAL_MACOS)
#include <crt_externs.h>
#else
extern char** environ;
#endif

namespace vinc::osal {
std::uint64_t current_process_id() noexcept {
    return static_cast<std::uint64_t>(::getpid());
}
}

namespace vinc::osal::detail {
namespace {
// The fixed standard-stream set, not a configurable resource budget.
constexpr std::size_t standard_stream_count = STDERR_FILENO + 1;

struct StdioSnapshots {
    std::array<int, standard_stream_count> descriptors{-1, -1, -1};

    StdioSnapshots() = default;
    StdioSnapshots(const StdioSnapshots&) = delete;
    StdioSnapshots(StdioSnapshots&& other) noexcept : descriptors(other.descriptors) {
        other.descriptors.fill(-1);
    }

    ~StdioSnapshots() {
        close();
    }

    void close() noexcept {
        for (int& descriptor : descriptors) {
            if (descriptor >= 0) {
                // Never retry close: even EINTR can leave this number reusable.
                (void)::close(descriptor);
                descriptor = -1;
            }
        }
    }
};

Result<StdioSnapshots> snapshot_stdio(const std::array<StdioMode, standard_stream_count>& modes,
                                     int first_source) {
    auto resources = acquire_resources(ErrorOperation::Spawn);
    if (!resources) {
        return std::unexpected(resources.error());
    }

    StdioSnapshots snapshots;
    for (std::size_t stream = 0; stream < modes.size(); ++stream) {
        if (modes[stream] != StdioMode::Inherit) {
            continue;
        }

        int duplicate;
        do {
            duplicate = ::fcntl(static_cast<int>(stream), F_DUPFD_CLOEXEC, first_source);
        } while (duplicate < 0 && errno == EINTR);
        if (duplicate < 0 && errno != EBADF) {
            return std::unexpected(native_error(ErrorOperation::Spawn, errno));
        }

        // EBADF records an absent stream. Only the child receives /dev/null.
        snapshots.descriptors[stream] = duplicate;
    }

    return snapshots;
}

Result<void> add_stdio_actions(posix_spawn_file_actions_t& actions,
                              const std::array<StdioMode, standard_stream_count>& modes,
                              const StdioSnapshots& snapshots, const ChildPipe* child_pipe) {
    for (std::size_t stream = 0; stream < modes.size(); ++stream) {
        int source = snapshots.descriptors[stream];
        if (modes[stream] == StdioMode::Capture) {
            // Capture sources already have independent ownership above all
            // bootstrap targets; stdin Capture is rejected by the public API.
            source = static_cast<int>(child_pipe->output(stream - 1));
        }

        const int target = static_cast<int>(stream);
        int error;
        if (source >= 0) {
            error = posix_spawn_file_actions_adddup2(&actions, source, target);
        } else {
            error = posix_spawn_file_actions_addopen(
                &actions, target, "/dev/null", stream == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0);
        }
        if (error) {
            return std::unexpected(native_error(ErrorOperation::Spawn, error));
        }
    }

    return {};
}
}

char pipe_platform_tag() noexcept {
    return 'p';
}

void close_pipe_transfer(std::intptr_t handle) noexcept {
    ::close(static_cast<int>(handle));
}

vinc::Result<std::intptr_t> duplicate_pipe_transfer(std::intptr_t source) {
    // PipeState's mutex may pin the endpoint before taking coordination. No
    // acquisition helper takes a PipeState/service lock in the reverse order.
    auto resources = acquire_resources(ErrorOperation::Spawn);
    if (!resources) {
        return std::unexpected(resources.error());
    }

    int duplicate;
    do {
        duplicate = fcntl(static_cast<int>(source), F_DUPFD_CLOEXEC, first_pipe_source_fd);
    } while (duplicate < 0 && errno == EINTR);
    if (duplicate < 0) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, errno));
    }

    return static_cast<std::intptr_t>(duplicate);
}

vinc::Result<std::string> read_pipe_bootstrap() {
    const char* value = std::getenv(pipe_bootstrap_name);
    if (!value) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::NotFound, vinc::osal::ErrorOperation::AdoptPipe});
    }

    return std::string(value);
}

vinc::Error native_error(vinc::osal::ErrorOperation operation, int value) noexcept {
    vinc::osal::ErrorCode code = vinc::osal::ErrorCode::SystemError;
    switch (value) {
    case ENOENT:
    case ENOTDIR:
        code = vinc::osal::ErrorCode::NotFound;
        break;
    case EACCES:
    case EPERM:
        code = vinc::osal::ErrorCode::PermissionDenied;
        break;
    case ENOMEM:
    case EMFILE:
    case ENFILE:
    case EAGAIN:
        code = vinc::osal::ErrorCode::ResourceExhausted;
        break;
    case ENOSYS:
    case ENOTSUP:
        code = vinc::osal::ErrorCode::Unsupported;
        break;
    case EINVAL:
    case E2BIG:
    case ENOEXEC:
        code = vinc::osal::ErrorCode::InvalidArgument;
        break;
    case ECHILD:
        code = vinc::osal::ErrorCode::ObservationLost;
        break;
    default:
        break;
    }

    return {code, operation, {detail::errno_source, value}};
}

struct ProcessImpl {
    pid_t pid = -1;
    int watch = -1;
    bool monitored = false;

    ~ProcessImpl() {
        if (watch >= 0) {
            release_watch(watch);
        }
    }
};

NativeProcess::NativeProcess(std::unique_ptr<ProcessImpl> impl) : impl_(std::move(impl)) {
}

NativeProcess::~NativeProcess() = default;

std::uint64_t NativeProcess::pid() const noexcept {
    return static_cast<std::uint64_t>(impl_->pid);
}

bool NativeProcess::event_driven() const noexcept {
    return impl_->monitored;
}

vinc::Result<std::unique_ptr<NativeProcess>>
NativeProcess::spawn(const SpawnOptions& options, NativeMonitor& monitor, ProcessId id,
                     const ChildPipe* child_pipe) {
    // The embedding application must not auto-reap or independently wait for
    // OSAL-owned children. Do not replace a host's global SIGCHLD disposition.
    struct sigaction disposition{};
    if (sigaction(SIGCHLD, nullptr, &disposition) != 0) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, errno));
    }

    if (disposition.sa_handler == SIG_IGN || (disposition.sa_flags & SA_NOCLDWAIT)) {
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::InvalidArgument, vinc::osal::ErrorOperation::Spawn});
    }

    std::map<std::string, std::string> environment;
    if (options.environment_mode == EnvironmentMode::Inherit) {
#if defined(VINC_OSAL_MACOS)
        char** inherited = *_NSGetEnviron();
#else
        char** inherited = environ;
#endif
        for (char** cursor = inherited; cursor && *cursor; ++cursor) {
            std::string entry(*cursor);
            const auto split = entry.find('=');
            if (split != std::string::npos) {
                environment[entry.substr(0, split)] = entry.substr(split + 1);
            }
        }
    }

    for (const auto& entry : options.environment) {
        if (entry.value) {
            environment[entry.name] = *entry.value;
        } else {
            environment.erase(entry.name);
        }
    }
    environment.erase(pipe_bootstrap_name);
    if (child_pipe && !child_pipe->inheritance().empty()) {
        environment[pipe_bootstrap_name] = child_pipe->bootstrap();
    }

    std::vector<std::string> environment_strings;
    environment_strings.reserve(environment.size());
    for (const auto& [name, value] : environment) {
        environment_strings.push_back(name + "=" + value);
    }

    std::vector<char*> envp;
    envp.reserve(environment_strings.size() + 1);
    for (auto& entry : environment_strings) {
        envp.push_back(entry.data());
    }
    envp.push_back(nullptr);
    std::vector<std::string> arguments;
    arguments.reserve(options.arguments.size() + 1);
    arguments.push_back(options.executable.native());
    arguments.insert(arguments.end(), options.arguments.begin(), options.arguments.end());
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (auto& argument : arguments) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    struct Actions {
        posix_spawn_file_actions_t value{};
        bool initialized = false;

        ~Actions() {
            if (initialized) {
                posix_spawn_file_actions_destroy(&value);
            }
        }
    } actions;

    struct Attributes {
        posix_spawnattr_t value{};
        bool initialized = false;

        ~Attributes() {
            if (initialized) {
                posix_spawnattr_destroy(&value);
            }
        }
    } attributes;

    int error = posix_spawn_file_actions_init(&actions.value);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
    actions.initialized = true;
    error = posix_spawnattr_init(&attributes.value);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
    attributes.initialized = true;

    const std::array modes{options.stdin_mode, options.stdout_mode, options.stderr_mode};
    const int first_snapshot_source = static_cast<int>(standard_stream_count) +
        (child_pipe ? static_cast<int>(child_pipe->inheritance().size()) : 0);
    auto snapshots = snapshot_stdio(modes, first_snapshot_source);
    if (!snapshots) {
        return std::unexpected(snapshots.error());
    }

    // Coordination is already released. Owned copies remain alive through
    // posix_spawn; later reuse/closure of parent stdio cannot redirect the child.
    auto stdio_actions = add_stdio_actions(actions.value, modes, *snapshots, child_pipe);
    if (!stdio_actions) {
        return std::unexpected(stdio_actions.error());
    }

    if (options.working_directory) {
#if defined(VINC_OSAL_HAS_SPAWN_CHDIR)
        error = posix_spawn_file_actions_addchdir_np(&actions.value, options.working_directory->c_str());
        if (error) {
            return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
        }
#else
        return std::unexpected(
            vinc::Error{vinc::osal::ErrorCode::Unsupported, vinc::osal::ErrorOperation::Spawn});
#endif
    }

    if (child_pipe) {
        const auto inherited = child_pipe->inheritance();
        for (std::size_t i = 0; i < inherited.size(); ++i) {
            error = posix_spawn_file_actions_adddup2(&actions.value, static_cast<int>(inherited[i]),
                                                     3 + static_cast<int>(i));
            if (error) {
                return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
            }
        }
    }
    short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (options.new_process_group) {
        flags |= POSIX_SPAWN_SETPGROUP;
        error = posix_spawnattr_setpgroup(&attributes.value, 0);
        if (error) {
            return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
        }
    }
#if defined(VINC_OSAL_MACOS)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
    // glibc >= 2.34, including Ubuntu 22.04. Close even descriptors opened by
    // other threads, instead of enumerating the parent's descriptor table.
    error = posix_spawn_file_actions_addclosefrom_np(
        &actions.value, first_snapshot_source);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
#endif
    sigset_t mask;
    sigemptyset(&mask);
    error = posix_spawnattr_setsigmask(&attributes.value, &mask);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    error = posix_spawnattr_setsigdefault(&attributes.value, &defaults);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
    error = posix_spawnattr_setflags(&attributes.value, flags);
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }

    auto native = std::unique_ptr<NativeProcess>(new NativeProcess(std::make_unique<ProcessImpl>()));
    error = posix_spawn(&native->impl_->pid, options.executable.c_str(), &actions.value, &attributes.value,
                        argv.data(), envp.data());
    // The child now owns its actions' destinations. Release the launch copies
    // before pidfd acquisition so they do not unnecessarily consume its budget.
    snapshots->close();
    if (error) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Spawn, error));
    }
    // No allocations after spawning. If event registration fails (including a
    // very fast exit on macOS), retain ownership and use waitpid/WNOHANG polling.
    // Only OSAL may reap these PIDs, so a live or unreaped child cannot be reused.
    auto watch = watch_process(monitor.implementation(), native->impl_->pid, id);
    if (watch) {
        native->impl_->watch = *watch;
        native->impl_->monitored = true;
    }

    return native;
}

vinc::Result<std::optional<ExitStatus>> NativeProcess::poll() noexcept {
    int status = 0;
    pid_t result;
    do {
        result = waitpid(impl_->pid, &status, WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result == 0) {
        return std::optional<ExitStatus>{};
    }

    if (result < 0) {
        return std::unexpected(native_error(vinc::osal::ErrorOperation::Observe, errno));
    }

    if (WIFEXITED(status)) {
        return std::optional(ExitStatus{ExitKind::Code, static_cast<std::uint32_t>(WEXITSTATUS(status))});
    }

    if (WIFSIGNALED(status)) {
        bool dumped = false;
#ifdef WCOREDUMP
        dumped = WCOREDUMP(status);
#endif
        return std::optional(
            ExitStatus{ExitKind::Signal, static_cast<std::uint32_t>(WTERMSIG(status)), dumped});
    }

    return std::optional<ExitStatus>{};
}

vinc::Result<TerminateResult> NativeProcess::terminate() noexcept {
    return kill_process(impl_->pid, impl_->watch);
}

} // namespace vinc::osal::detail
