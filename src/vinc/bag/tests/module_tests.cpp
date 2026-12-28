#include "../../../../tests/support/manager.hpp"
#include <vinc/bag/bag.hpp>
#include <vinc/osal/path.hpp>
#include <vinc_messages/Frame.hpp>
#include <sqlite3.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
constexpr auto operation_budget = 20s;
constexpr auto observe_interval = 50ms;
constexpr auto discovery_grace = 1200ms;
constexpr std::uint64_t burst_records = 512;
constexpr std::size_t burst_payload_bytes = 64;
constexpr std::uint32_t burst_ring_slots = 1024;
constexpr std::uint64_t burst_message_bytes = 8192;
constexpr unsigned payload_pattern_modulus = 251;
std::function<void()> diagnostics;

void check(bool condition, const char* text) {
    if (!condition) {
        throw std::runtime_error(text);
    }
}

template <class T> T take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    return std::move(*result);
}

void take(Result<void> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
}

template <class Predicate> void until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + operation_budget;
    while (!predicate()) {
        if (diagnostics) {
            diagnostics();
        }

        check(std::chrono::steady_clock::now() < deadline, "bounded module observation");
        std::this_thread::sleep_for(observe_interval);
    }
}

void command(ModuleManager& manager, const std::string& name, std::vector<std::string> args) {
    std::cout << "command " << name << " " << args.front() << '\n';
    check(take(manager.command(name, std::move(args), std::chrono::steady_clock::now() + operation_budget)).return_code ==
              0,
          "module command succeeds");
}

void start(ModuleManager& manager, const std::string& type, std::vector<std::string> args) {
    const auto mid = take(manager.start_module(type, std::move(args)));
    take(manager.wait_started(mid));
}

void stop(ModuleManager& manager, const std::string& name) {
    take(manager.stop_module(name, std::chrono::steady_clock::now() + operation_budget));
}
}

void check_recorded_times(const std::filesystem::path& path) {
    sqlite3* database = nullptr;
    const auto filename = take(vinc::osal::path_to_utf8(path / "recording.sqlite"));
    check(sqlite3_open_v2(filename.c_str(), &database, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
          "open dual-clock recording");
    sqlite3_stmt* statement = nullptr;
    check(sqlite3_prepare_v2(database,
                            "SELECT source_utc_ns,source_monotonic_ns,receive_monotonic_ns FROM messages",
                            -1, &statement, nullptr) == SQLITE_OK, "read distinct timestamp columns");
    std::size_t count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        // SQLite owns UTF-8 text until the next step/finalize; copy its bytes into
        // a char string, which may alias any byte representation.
        const std::string utc(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
        const std::string monotonic(reinterpret_cast<const char*>(sqlite3_column_text(statement, 1)));
        const std::string received(reinterpret_cast<const char*>(sqlite3_column_text(statement, 2)));
        check(utc.size() == 20 && monotonic.size() == 20 && received.size() == 20,
              "timestamps use fixed-width unsigned text");
        check(std::stoull(utc) > 1'000'000'000'000'000'000ULL && std::stoull(monotonic) > 0 &&
                  std::stoull(received) >= std::stoull(monotonic), "record actual publication and receive clocks");
        ++count;
    }
    sqlite3_finalize(statement);
    sqlite3_close(database);
    check(count == 3, "all recorded messages retain both publication times");
}

void check_burst_payloads(const std::filesystem::path& path) {
    sqlite3* raw_database = nullptr;
    const auto filename = take(osal::path_to_utf8(path / "recording.sqlite"));
    const auto opened = sqlite3_open_v2(filename.c_str(), &raw_database, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw_database, sqlite3_close);
    check(opened == SQLITE_OK, "open burst recording");
    sqlite3_stmt* raw_statement = nullptr;
    const auto prepared = sqlite3_prepare_v2(database.get(),
        "SELECT payload FROM messages ORDER BY id", -1, &raw_statement, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw_statement, sqlite3_finalize);
    check(prepared == SQLITE_OK, "read burst payloads");
    std::uint64_t sequence = 0;
    int step = SQLITE_OK;
    while ((step = sqlite3_step(statement.get())) == SQLITE_ROW) {
        // SQLite owns the BLOB through this step; from_bytes validates and copies.
        const auto* bytes = static_cast<const std::byte*>(sqlite3_column_blob(statement.get(), 0));
        const auto size = static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), 0));
        auto message = take(Frame::from_bytes({bytes, size}));
        ++sequence;
        check(message->data().sequence == sequence, "burst ordering/no duplicate or missing record");
        check(message->data().payload.size() == burst_payload_bytes, "burst payload size");
        for (auto byte : std::as_const(message->data().payload)) {
            check(byte == sequence % payload_pattern_modulus, "burst payload integrity");
        }
    }
    check(step == SQLITE_DONE && sequence == burst_records, "all burst records decoded");
}

namespace {
void check_catalog_payloads(const std::filesystem::path& directory, std::size_t initial) {
    sqlite3* raw = nullptr;
    const auto file = take(osal::path_to_utf8(directory / "recording.sqlite"));
    const auto opened = sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
    check(opened == SQLITE_OK, "open catalog recording");
    sqlite3_stmt* query = nullptr;
    const auto prepared = sqlite3_prepare_v2(raw,
        "SELECT topic,payload FROM messages WHERE publisher='catalog'", -1, &query, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(query, sqlite3_finalize);
    check(prepared == SQLITE_OK, "read catalog recording");
    std::vector<unsigned> seen(initial + 1);
    int step = SQLITE_OK;
    while ((step = sqlite3_step(query)) == SQLITE_ROW) {
        // SQLite owns the UTF-8 and BLOB bytes until the next step.
        const auto* topic = static_cast<const char*>(sqlite3_column_blob(query, 0));
        const auto length = static_cast<std::size_t>(sqlite3_column_bytes(query, 0));
        const auto* bytes = static_cast<const std::byte*>(sqlite3_column_blob(query, 1));
        const auto size = static_cast<std::size_t>(sqlite3_column_bytes(query, 1));
        check(topic && bytes, "empty catalog row");
        auto decoded = take(Frame::from_bytes({bytes, size}));
        const auto index = decoded->data().sequence.get();
        check(index <= initial && std::string_view(topic, length) == "catalog/" + std::to_string(index),
              "wrong recorded Topic or payload");
        ++seen[index];
    }

    check(step == SQLITE_DONE, "read all catalog rows");
    for (std::size_t index = 0; index < initial; ++index) {
        check(seen[index] == 1, "missing or duplicate catalog sample");
    }
    check(seen.back() == 2, "late and re-registered Publisher both recorded");
}

void catalog_test(ModuleManager& manager, const std::filesystem::path& root, std::int32_t count,
                  const std::string& trace) {
    const auto query = [&](std::vector<std::string> args) {
        return take(manager.command("catalog", std::move(args), std::chrono::steady_clock::now() + operation_budget)).return_code;
    };
    const auto active = [&](std::int32_t expected) {
        until([&] {
            return query({"active"}) == expected;
        });
    };
    const auto wait_written = [&](const char* name, std::uint64_t expected) {
        until([&] {
            auto info = bag::inspect(root / name);
            return info && info->counters.written == expected;
        });
    };
    const auto finish = [&](const char* name) {
        command(manager, "recorder", {"finish"});
        until([&] {
            auto info = bag::inspect(root / name);
            return info && info->completed;
        });
        active(0);
        stop(manager, "recorder");
        return take(bag::inspect(root / name));
    };
    const auto last = std::to_string(count - 1);
    const auto end = std::to_string(count);
    const auto extended = std::to_string(count + 1);
    start(manager, "catalogPublisher", {end});
    active(0);
    start(manager, "bagRecorder", {"record", take(osal::path_to_utf8(root / "selected")),
                                   "--topic", "catalog/0", "--topic", "catalog/" + last});
    active(2);
    command(manager, "catalog", {"send", "0", "1"});
    command(manager, "catalog", {"send", last, end});
    wait_written("selected", 2);
    const auto selected = finish("selected");
    check(selected.topics.size() == 2 && selected.sources.size() == 2, "selection activated another source");

    // Reserve the only Reader on one Topic before --all. Others must progress.
    start(manager, "messageBusTest", {"--name", "blocker", "sub", "catalog/0"});
    const auto directory = take(osal::path_to_utf8(root / "all"));
    start(manager, "bagRecorder", {"record", directory, "--all"});
    active(count);
    command(manager, "recorder", {"status"});
    until([&] {
        diagnostics();
        return trace.find("coverage_gaps=1 uncovered=1") != std::string::npos &&
               trace.find("uncovered=catalog/0 reason=") != std::string::npos;
    });
    check(query({"recording", "0"}) == 0, "blocked reader attributed to Recorder");
    command(manager, "catalog", {"send", "1", last});
    wait_written("all", count - 2);
    // Keep membership unchanged and wake just one source after the burst
    // has reached SQLite. Do not send a Recorder command to prompt a scan.
    command(manager, "catalog", {"send", last, end});
    wait_written("all", count - 1);
    stop(manager, "blocker");
    until([&] {
        return query({"recording", "0"}) == 1;
    });
    active(count);
    command(manager, "catalog", {"send", "0", "1"});
    wait_written("all", count);
    command(manager, "recorder", {"status"});
    until([&] {
        diagnostics();
        return trace.find("coverage_gaps=1 uncovered=0") != std::string::npos;
    });

    for (int generation = 1; generation <= 2; ++generation) {
        command(manager, "catalog", {"add"});
        active(count + 1);
        command(manager, "catalog", {"send", end, extended});
        wait_written("all", count + generation);
        command(manager, "catalog", {"remove"});
        until([&] {
            return query({"recording", end}) == 0;
        });
    }

    const auto all = finish("all");
    const auto expected = static_cast<std::size_t>(count);
    check(all.topics.size() == expected + 1 && all.sources.size() == expected + 2,
          "missing late Topic or replacement source");
    check(all.counters.written == expected + 2 && !all.counters.bus_lost &&
          !all.counters.queue_dropped && !all.counters.oversized, "unexpected catalog loss");
    check_catalog_payloads(root / "all", expected);
    start(manager, "bagRecorder", {});
    command(manager, "recorder", {"info", directory});
    until([&] {
        diagnostics();
        return trace.find("bag: completed=1 written=" + std::to_string(expected + 2)) != std::string::npos &&
               trace.find("publisher=catalog publisher_id=") != std::string::npos;
    });

    // Hold a callback after the first copy. Exactly two further samples can survive.
    constexpr unsigned burst = 8;
    command(manager, "recorder", {"record", take(osal::path_to_utf8(root / "loss")), "--topic", "catalog/0"});
    active(1);
    command(manager, "recorder", {"test-gate", take(osal::path_to_utf8(root))});
    command(manager, "catalog", {"send", "0", "1"});
    until([&] {
        return std::filesystem::exists(root / "holding");
    });
    for (unsigned index = 0; index < burst; ++index) {
        command(manager, "catalog", {"send", "0", "1"});
    }
    std::ofstream(root / "release").close();
    wait_written("loss", 3);
    const auto loss = finish("loss");
    check(loss.counters.bus_lost == burst - 2 && !loss.counters.queue_dropped && !loss.counters.oversized,
          "ring overwrite counted in wrong category");
    until([&] {
        diagnostics();
        return trace.find("bag: warning: queue_dropped=0 oversized=0 bus_lost=6") != std::string::npos;
    });
    stop(manager, "catalog");
    std::cout << "catalog=" << count << " selected=2 all=" << all.counters.written
              << " gaps=1 recovered=1 lost=" << loss.counters.bus_lost << std::endl;
}
}

int main(int argc, char** argv) {
    try {
        const bool catalog = argc == 5;
        check(argc == 4 || catalog, "plugin arguments");
        message_bus::Limits limits;
        if (catalog) {
            limits.subscribers_per_topic = 1;
        }
        auto manager = take(vinc::test::create_manager(limits));
        auto output = take(manager->output_hub().subscribe());
        std::string trace;
        auto drain_output = [&] {
            for (const auto& event : output.take().events) {
                trace += event->bytes;
                std::cout << event->bytes;
            }
        };
        diagnostics = drain_output;
        ModuleType recorder{"bagRecorder", std::filesystem::absolute(argv[1]), {}};
        recorder.policy.stop_timeout = operation_budget;
        take(manager->register_module_type(recorder));
        take(manager->register_module_type(
            {"messageBusTest", std::filesystem::absolute(argv[2]), {}}));
        const auto root = std::filesystem::temp_directory_path() / vinc::test::instance_name();
        check(std::filesystem::create_directory(root), "exclusive test directory");
        const auto shutdown = [&] {
            manager->begin_shutdown();
            take(manager->wait_shutdown(std::chrono::steady_clock::now() + operation_budget));
            std::cout << "bag module passed: " << root.string() << '\n';
            check(std::filesystem::weakly_canonical(root).parent_path() ==
                      std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()),
                  "cleanup boundary");
            std::filesystem::remove_all(root);
        };
        if (catalog) {
            const auto count = std::stoi(argv[4]);
            check(count > 2 && count < INT32_MAX - 2, "catalog size");
            take(manager->register_module_type(
                {"catalogPublisher", std::filesystem::absolute(argv[3]), {}}));
            catalog_test(*manager, root, count, trace);
            shutdown();
            return 0;
        }

        auto path_text = [&](const char* name) {
            return take(osal::path_to_utf8(root / name));
        };
        // Even a registration addressed to this very Module must not add
        // a payload reader through the Recorder's general-purpose image path.
        start(*manager, "messageBusTest", {"--name", "privateSource", "pub", "!recorder/image", "2", "8192"});
        start(*manager, "bagRecorder", {"record", path_text("known"), "--all"});
        start(*manager, "messageBusTest", {"--name", "first", "pub", "camera/data", "8", "8192"});
        start(*manager, "messageBusTest", {"--name", "second", "pub", "camera/data", "8", "8192"});
        std::this_thread::sleep_for(discovery_grace);
        command(*manager, "first", {"push", "1", "64"});
        command(*manager, "second", {"push", "2", "64"});
        command(*manager, "privateSource", {"push", "42", "64"});
        until([&] {
            auto info = bag::inspect(root / "known");
            return info && info->counters.written >= 2;
        });
        command(*manager, "recorder", {"status"});
        until([&] {
            drain_output();
            return trace.find("coverage_gaps=0 uncovered=0") != std::string::npos;
        });
        check(take(manager->command("privateSource", {"subscribers"},
            std::chrono::steady_clock::now() + operation_budget)).return_code == 0, "Recorder acquired dedicated reader");
        stop(*manager, "privateSource");
        stop(*manager, "first");
        start(*manager, "messageBusTest", {"--name", "first", "pub", "camera/data", "8", "8192"});
        std::this_thread::sleep_for(discovery_grace);
        command(*manager, "first", {"push", "3", "64"});
        until([&] {
            auto info = bag::inspect(root / "known");
            return info && info->sources.size() == 3;
        });
        command(*manager, "recorder", {"finish"});
        until([&] {
            auto info = bag::inspect(root / "known");
            return info && info->completed;
        });
        command(*manager, "recorder", {"info", path_text("known")});
        auto known = take(bag::inspect(root / "known"));
        check(known.counters.written == 3 && known.topics.size() == 1, "all publishes recorded exactly once");
        const Error unsupported{bag::ErrorCode::DedicatedTopicUnsupported, bag::ErrorOperation::Command};
        for (const char* name : {"!privateSource/image", "!/privateSource/recorder/image"}) {
            auto rejected = manager->command("recorder", {"record", path_text("blocked"), "--topic", name},
                std::chrono::steady_clock::now() + operation_budget);
            check(!rejected && rejected.error().causes().size() == 1 &&
                  rejected.error().causes().front() == unsupported.record() &&
                  !std::filesystem::exists(root / "blocked"), "explicit dedicated recording not rejected cleanly");
        }
        check_recorded_times(root / "known");
        check(known.sources.size() == 3 &&
                  known.sources.front().publisher_id != known.sources.back().publisher_id,
              "restart preserves source identity");
        // Retain the whole burst even if the consumer is descheduled. This is a
        // functional check, not an OS timing threshold or a zero-loss promise.
        start(*manager, "messageBusTest",
              {"--name", "burstPublisher", "pub", "camera/burst", std::to_string(burst_ring_slots),
               std::to_string(burst_message_bytes)});
        command(*manager, "recorder", {"record", path_text("burst"), "--topic", "camera/burst"});
        until([&] {
            return take(manager->command("burstPublisher", {"subscribers"},
                std::chrono::steady_clock::now() + operation_budget)).return_code == 1;
        });
        command(*manager, "burstPublisher", {"burst", std::to_string(burst_records),
                                             std::to_string(burst_payload_bytes)});
        until([&] {
            auto info = bag::inspect(root / "burst");
            return info && info->counters.written == burst_records;
        });
        command(*manager, "recorder", {"finish"});
        until([&] {
            auto info = bag::inspect(root / "burst");
            return info && info->completed;
        });
        const auto burst = take(bag::inspect(root / "burst"));
        check(burst.counters.received == burst_records && burst.counters.queue_dropped == 0 &&
              burst.counters.bus_lost == 0 && burst.counters.oversized == 0,
              "burst received/written/loss counters remain distinct");
        check_burst_payloads(root / "burst");
        stop(*manager, "burstPublisher");
        command(*manager, "recorder",
                {"record", path_text("bounded"), "--topic", "camera/data", "--message-bytes", "2048"});
        std::this_thread::sleep_for(discovery_grace);
        command(*manager, "first", {"push", "4", "4096"});
        until([&] {
            auto info = bag::inspect(root / "bounded");
            return info && info->counters.oversized == 1;
        });
        command(*manager, "first", {"push", "5", "64"});
        until([&] {
            auto info = bag::inspect(root / "bounded");
            return info && info->counters.written == 1;
        });
        stop(*manager, "recorder");
        check(take(bag::inspect(root / "bounded")).completed, "normal module stop drains queue");
        start(*manager, "bagRecorder", {"record", path_text("fault"), "--all"});
        until([&] {
            auto info = bag::inspect(root / "fault");
            return info && !info->topics.empty();
        });
        sqlite3* blocker = nullptr;
        const auto blocked_file = take(osal::path_to_utf8(root / "fault" / "recording.sqlite"));
        check(sqlite3_open(blocked_file.c_str(), &blocker) == SQLITE_OK, "open disk-contention fixture");
        sqlite3_busy_timeout(blocker, vinc::config::bag_sqlite_busy_timeout_ms);
        check(sqlite3_exec(blocker, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
              "hold writer beyond its contention budget");
        command(*manager, "first", {"push", "7", "64"});
        until([&] {
            drain_output();
            return trace.find("recording stopped:") != std::string::npos;
        });
        sqlite3_exec(blocker, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_close(blocker);
        check(!take(bag::inspect(root / "fault")).completed, "fault stays incomplete");
        command(*manager, "recorder", {"record", path_text("after-fault"), "--topic", "camera/data"});
        std::this_thread::sleep_for(discovery_grace);
        command(*manager, "first", {"push", "8", "64"});
        until([&] {
            auto info = bag::inspect(root / "after-fault");
            return info && info->counters.written == 1;
        });
        stop(*manager, "recorder");
        check(take(bag::inspect(root / "after-fault")).completed,
              "same Module recovers with a new recording");
        // Exercise the CLI limit through the real Plugin and shared-memory Bus.
        constexpr std::uint64_t payload_bytes = 1024 * 1024;
        constexpr std::uint64_t database_bytes = 4 * payload_bytes;
        start(*manager, "messageBusTest",
              {"--name", "largePublisher", "pub", "camera/quota", "2", std::to_string(2 * payload_bytes)});
        start(*manager, "bagRecorder",
              {"record", path_text("quota"), "--topic", "camera/quota", "--database-bytes",
               std::to_string(database_bytes)});
        until([&] {
            auto info = bag::inspect(root / "quota");
            return info && !info->topics.empty();
        });
        const auto trace_start = trace.size();
        for (int sequence = 1; sequence <= 4; ++sequence) {
            command(*manager, "largePublisher",
                    {"push", std::to_string(sequence), std::to_string(payload_bytes)});
            until([&] {
                auto info = bag::inspect(root / "quota");
                return (info && info->counters.written >= static_cast<std::uint64_t>(sequence)) ||
                       trace.find("recording stopped:", trace_start) != std::string::npos;
            });
        }
        check(trace.find("recording stopped:", trace_start) != std::string::npos,
              "quota failure reported through Module output");
        const auto quota = take(bag::inspect(root / "quota"));
        check(!quota.completed && quota.counters.written == 3, "quota preserves prior committed messages");
        check(std::filesystem::file_size(root / "quota" / "recording.sqlite") <= database_bytes,
              "Module database obeys CLI bound");
        command(*manager, "recorder", {"status"});
        command(*manager, "first", {"push", "9", "64"});
        command(*manager, "recorder", {"record", path_text("after-quota"), "--all"});
        command(*manager, "recorder", {"finish"});
        until([&] {
            auto info = bag::inspect(root / "after-quota");
            return info && info->completed;
        });
        stop(*manager, "recorder");
        stop(*manager, "largePublisher");
        take(manager->unregister_module_type("bagRecorder"));
        recorder.library = std::filesystem::absolute(argv[3]);
        take(manager->register_module_type(recorder));
        start(*manager, "bagRecorder", {"record", path_text("unknown"), "--all"});
        until([&] {
            auto info = bag::inspect(root / "unknown");
            return info && info->topics.size() == 1;
        });
        // Persisting discovery metadata can precede the subscription ACK.
        // Observe the actual endpoint before publishing the one required image.
        until([&] {
            return take(manager->command("first", {"subscribers"},
                std::chrono::steady_clock::now() + operation_budget)).return_code == 1;
        });
        command(*manager, "first", {"push", "6", "64"});
        until([&] {
            auto info = bag::inspect(root / "unknown");
            return info && info->counters.written == 1;
        });
        command(*manager, "recorder", {"status"});
        stop(*manager, "recorder");
        auto unknown = take(bag::inspect(root / "unknown"));
        check(unknown.completed && unknown.counters.written == 1 && !unknown.topics.front().topic.type_known,
              "unknown type records payload without concrete headers");
        {
            sqlite3* raw_database = nullptr;
            const auto filename = take(osal::path_to_utf8(root / "unknown" / "recording.sqlite"));
            const auto opened = sqlite3_open_v2(filename.c_str(), &raw_database, SQLITE_OPEN_READONLY, nullptr);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw_database, sqlite3_close);
            check(opened == SQLITE_OK, "open unknown image recording");
            sqlite3_stmt* raw_statement = nullptr;
            const auto prepared = sqlite3_prepare_v2(database.get(), "SELECT payload FROM messages",
                                                     -1, &raw_statement, nullptr);
            std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw_statement, sqlite3_finalize);
            check(prepared == SQLITE_OK && sqlite3_step(statement.get()) == SQLITE_ROW, "unknown payload exists");
            const auto* bytes = static_cast<const std::byte*>(sqlite3_column_blob(statement.get(), 0));
            const auto size = static_cast<std::size_t>(sqlite3_column_bytes(statement.get(), 0));
            auto decoded = take(Frame::from_bytes({bytes, size}));
            check(decoded->data().sequence == 6 && decoded->data().payload.size() == 64,
                  "external schema decodes unknown recorded payload");
            for (auto byte : std::as_const(decoded->data().payload)) {
                check(byte == 6, "unknown payload bytes preserved");
            }
            check(decoded->data().detections.size() == 1 && decoded->data().detections[0].data().id == 6 &&
                      decoded->data().detections[0].data().label.str() == "nested detection",
                  "unknown nested record and string preserved");
            check(sqlite3_step(statement.get()) == SQLITE_DONE, "unknown exactly once");
        }
        start(*manager, "bagRecorder", {});
        command(*manager, "recorder", {"info", path_text("known")});
        until([&] {
            drain_output();
            return trace.find("unknown type (recording image)") != std::string::npos &&
                   trace.find("unknown type") != std::string::npos;
        });
        sqlite3* database = nullptr;
        const auto filename = take(osal::path_to_utf8(root / "known" / "recording.sqlite"));
        check(sqlite3_open(filename.c_str(), &database) == SQLITE_OK, "open schema metadata fixture");
        check(sqlite3_exec(database, "UPDATE topics SET type='test'", nullptr, nullptr, nullptr) == SQLITE_OK,
              "simulate a different version of a locally named type");
        sqlite3_close(database);
        command(*manager, "recorder", {"info", path_text("known")});
        until([&] {
            drain_output();
            return trace.find("schema mismatch") != std::string::npos;
        });
        shutdown();
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
