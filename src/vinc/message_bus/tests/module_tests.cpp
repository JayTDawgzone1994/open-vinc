#include "../../../../tests/support/manager.hpp"
// End-to-end Message Bus tests through independent Module processes and the central BusManager.
// Verify multiple Publishers, copied reads, loans, topology changes and crash cleanup.

#include <vinc/module/host/module_manager.hpp>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <future>
using namespace vinc;
using namespace std::chrono_literals;

namespace {
constexpr auto heartbeat_interval = 100ms;
constexpr auto heartbeat_timeout = 1500ms;
constexpr auto startup_timeout = 15s;
constexpr auto running_timeout = 18s;
constexpr auto command_timeout = 10s;
constexpr auto topology_timeout = 5s;
constexpr auto topology_retry_interval = 10ms;
constexpr auto crash_command_timeout = 2s;
constexpr auto blocked_writer_probe = 1700ms; // Deliberately longer than heartbeat_timeout.
constexpr auto shutdown_timeout = 5s;
// Helper wire return codes are independent expectations, not derived from ErrorCode.
constexpr int no_new_data = -101;
constexpr int no_published_data = -102;
constexpr int outstanding_loan = -103;
constexpr int invalid_loan = -104;
constexpr int no_subscribers = 1;
constexpr int unavailable_loan = 1;
constexpr int capacity_exceeded = -106;
constexpr int type_mismatch = -107;
constexpr std::size_t topology_readers = 128;
constexpr std::size_t topology_publishers = 16;
constexpr std::size_t exit_topics = 160;
}

void check(bool value, const char* text) {
    if (!value) {
        throw std::runtime_error(text);
    }
}

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    try {
        auto manager_owner = vinc::test::create_manager();
        if (!manager_owner) {
            throw std::runtime_error(vinc::error_to_string(manager_owner.error()));
        }
        auto& manager = **manager_owner;
        ModulePolicy policy;
        policy.heartbeat_interval = heartbeat_interval;
        policy.heartbeat_timeout = heartbeat_timeout;
        policy.startup_timeout = startup_timeout;
        check(bool(manager.register_module_type(
                  {"messageBusTest", std::filesystem::absolute(argv[1]), policy})),
              "register helper");
        unsigned instance = 0;
        auto start = [&](std::vector<std::string> args) {
            args.insert(args.begin(), {"--name", "messageBusFixture" + std::to_string(++instance)});
            auto name = manager.start_module("messageBusTest", std::move(args));
            check(bool(name), "start helper");
            auto result = manager.wait_running(*name, control::Clock::now() + running_timeout);
            if (!result) {
                const auto snapshot = manager.inspect(*name);
                throw std::runtime_error(vinc::error_to_string(result.error()));
            }

            return manager.inspect(*name)->name;
        };
        auto command = [&](const std::string& module, std::vector<std::string> args) {
            auto result = manager.command(module, std::move(args), control::Clock::now() + command_timeout);
            if (!result) {
                throw std::runtime_error(vinc::error_to_string(result.error()));
            }

            return result->return_code;
        };
        auto eventually = [&](auto predicate) {
            const auto end = control::Clock::now() + topology_timeout;
            while (control::Clock::now() < end) {
                if (predicate()) {
                    return true;
                }

                std::this_thread::sleep_for(topology_retry_interval);
            }

            return predicate();
        };
        // Scenario: registration before any Publisher and the copied publication path.
        auto subscriber = start({"sub", "camera/frames"});
        check(command(subscriber, {"last"}) == no_published_data,
              "get_last before Publisher fails immediately");
        check(command(subscriber, {"next"}) == no_new_data, "next before Publisher fails immediately");
        check(command(subscriber, {"summary-publishers"}) == 0, "initial subscriber-only summary");
        auto primary_publisher = start({"pub", "camera/frames", "1", "4194304"});
        const auto reader_mid = std::to_string(manager.inspect(subscriber)->mid);
        check(command(primary_publisher, {"subscriber-count"}) == 1, "initial get_last demand");
        check(command(subscriber, {"hold-callback", "camera/frames"}) == 0, "additional callback on same MID");
        check(eventually([&] {
            return command(primary_publisher, {"subscriber-count"}) == 2;
        }), "callback and pull subscriptions count independently");
        check(command(primary_publisher, {"subscriptions-of", subscriber, reader_mid}) == 2,
              "central supplies authenticated reader name and MID for both endpoints");
        check(command(subscriber, {"release-subscription"}) == 0, "release extra callback");
        check(eventually([&] {
            return command(primary_publisher, {"subscriber-count"}) == 1;
        }), "closing callback retains the pull subscriber");
        check(command(primary_publisher, {"slots"}) == 2, "one requested slot becomes two");
        check(command(primary_publisher, {"wrong-schema"}) == type_mismatch,
              "topic schema mismatch rejected");
        check(command(primary_publisher, {"push", "1"}) == 0, "local push");
        check(eventually([&] {
                  return command(subscriber, {"last"}) == 1;
              }),
              "first shared message");
        check(command(subscriber, {"last"}) == 1, "latest repeats");
        check(command(subscriber, {"publisher-is", primary_publisher}) == 1,
              "publisher metadata must identify the Module, not the topic prefix");
        check(command(subscriber, {"next"}) == 1, "latest did not advance next");
        check(command(subscriber, {"next"}) == no_new_data, "no new message");
        // Scenario: a large nested loan is invisible until committed.
        check(command(primary_publisher, {"loan", "2", "2097152"}) == 0, "shared loan with large payload");
        check(command(subscriber, {"last"}) == 1, "last remains visible during loan");
        check(command(primary_publisher, {"loan", "99"}) == outstanding_loan, "second loan fails");
        check(command(primary_publisher, {"push", "99"}) == outstanding_loan,
              "push cannot bypass outstanding loan");
        check(command(primary_publisher, {"commit"}) == 0, "commit shared message");
        check(command(subscriber, {"next"}) == 2, "large nested message received");
        check(command(subscriber, {"copy-size"}) == 2097152, "full payload copied");
        // Scenario: independent next cursors and latest reads across two Publishers.
        auto history_subscriber = start({"sub", "camera/frames"});
        check(command(history_subscriber, {"next"}) == 1, "default subscription starts oldest retained");
        auto new_only_subscriber = start({"sub", "camera/frames", "new"});
        check(command(new_only_subscriber, {"next"}) == no_new_data,
              "new-only cursor starts at subscription");
        check(command(new_only_subscriber, {"last"}) == 2, "latest is independent of new-only cursor");
        auto secondary_publisher = start({"pub", "camera/frames", "3", "8192"});
        check(command(secondary_publisher, {"push", "3"}) == 0, "second Publisher");
        check(eventually([&] {
                  return command(subscriber, {"last"}) == 3;
              }),
              "dynamic Publisher attachment");
        check(command(subscriber, {"publisher-is", secondary_publisher}) == 1,
              "shared topic must preserve the second Module publisher identity");
        check(command(primary_publisher, {"push", "4"}) == 0, "publish after second Publisher");
        check(command(subscriber, {"next"}) == 3 && command(subscriber, {"next"}) == 4,
              "merge visible candidates by timestamp");
        check(command(secondary_publisher, {"push", "5", "9000"}) == capacity_exceeded, "oversize fails");
        check(command(secondary_publisher, {"published"}) == 1 && command(subscriber, {"last"}) == 4,
              "failed push preserves publication history");
        check(command(primary_publisher, {"push", "5"}) == 0 &&
                  command(primary_publisher, {"push", "6"}) == 0,
              "overwrite oldest history");
        check(command(history_subscriber, {"next"}) == 3 && command(history_subscriber, {"next"}) == 5 &&
                  command(history_subscriber, {"next"}) == 6,
              "slow next skips only overwritten entries");
        check(command(primary_publisher, {"loan", "7"}) == 0 && command(primary_publisher, {"drop"}) == 0,
              "discard outstanding object");
        check(command(primary_publisher, {"loan", "8"}) == outstanding_loan,
              "dropped loan remains outstanding");
        check(command(subscriber, {"last"}) == 6, "abandoned loan leaves last published message");
        check(command(subscriber, {"summary-publishers"}) == 2, "two Publisher summaries match exact diagnostics");
        // Scenario: Publisher death retires history but preserves received local copies.
        (void)manager.command(primary_publisher, {"crash"}, control::Clock::now() + crash_command_timeout);
        check(eventually([&] {
                  return manager.inspect(primary_publisher)->state == ModuleState::Failed;
              }),
              "Publisher death detected");
        check(eventually([&] {
                  return command(subscriber, {"last"}) == 3;
              }),
              "dead Publisher history retired");
        check(command(history_subscriber, {"copy-value"}) == 6, "received copy survives Publisher death");
        check(command(secondary_publisher, {"push", "9"}) == 0, "other Publisher survives");
        check(command(subscriber, {"next"}) == 9, "subscription survives Publisher death");
        check(command(subscriber, {"summary-publishers"}) == 1, "retired Publisher losses survive in summary");
        check(command(secondary_publisher, {"close"}) == 0, "normal Publisher close");
        check(eventually([&] {
                  return command(subscriber, {"last"}) == no_published_data;
              }),
              "last Publisher removal gives no data");
        // reset() retires the ring locally before the registry sees its release.
        // The next request on the releasing Session must wait for the ACK.
        check(command(secondary_publisher, {"summary-publishers"}) == 0, "summary follows its own release ACK");
        check(command(subscriber, {"summary-publishers"}) == 0, "subscriber-only summary remains visible");
        auto restarted = start({"pub", "camera/frames", "2", "8192"});
        check(command(restarted, {"push", "10"}) == 0, "new Publisher instance");
        check(eventually([&] {
                  return command(subscriber, {"next"}) == 10;
              }),
              "new instance has independent cursor");
        // Scenario: heartbeat survives a blocked copy; confirmed reader death releases it.
        auto pinned_reader = start({"sub", "fault"});
        auto blocked_writer = start({"pub", "fault", "2", "8192"});
        check(command(blocked_writer, {"push", "20"}) == 0, "fault setup first message");
        check(eventually([&] {
                  return command(pinned_reader, {"last"}) == 20;
              }),
              "reader attachment before pin");
        check(command(pinned_reader, {"pin"}) == 0, "hold reader at copy boundary");
        check(command(blocked_writer, {"push", "21"}) == 0, "other slot remains writable");
        auto waiting = std::async(std::launch::async, [&] {
            return command(blocked_writer, {"push", "22"});
        });
        check(waiting.wait_for(blocked_writer_probe) == std::future_status::timeout,
              "collision waits past heartbeat timeout");
        check(manager.inspect(blocked_writer)->state == ModuleState::Running &&
                  manager.inspect(pinned_reader)->state == ModuleState::Running,
              "heartbeats survive blocked writer and pinned reader");
        (void)manager.command(pinned_reader, {"crash"}, control::Clock::now() + crash_command_timeout);
        check(waiting.get() == 0, "confirmed reader death releases writer");
        check(eventually([&] {
            return command(blocked_writer, {"subscriber-count"}) == 0;
        }), "confirmed exit removes dead demand");
        auto replacement = start({"sub", "fault"});
        const auto replacement_mid = std::to_string(manager.inspect(replacement)->mid);
        check(eventually([&] {
            return command(blocked_writer, {"subscriber-count"}) == 1;
        }), "new generation restores demand");
        check(command(blocked_writer, {"subscriptions-of", replacement, replacement_mid}) == 1,
              "only the live generation remains");
        check(bool(manager.stop_module(replacement, control::Clock::now() + shutdown_timeout)),
              "stop replacement reader");
        check(command(blocked_writer, {"collisions"}) == 1 && command(blocked_writer, {"waited"}) == 1,
              "collision count and duration recorded");
        check(bool(manager.stop_module(blocked_writer, control::Clock::now() + shutdown_timeout)),
              "stop recovered writer");

        // A Lazy writer must survive its last reader's death with a loan in flight.
        const auto lazy = start({"lazy-pub", "lazy/handoff", "2", "8192"});
        check(command(lazy, {"push", "1"}) == no_subscribers, "idle publication");
        check(command(lazy, {"loan", "1"}) == unavailable_loan, "idle loan");
        const auto first = start({"sub", "lazy/handoff"});
        check(eventually([&] {
            return command(lazy, {"subscriber-count"}) == 1;
        }), "first Lazy demand");
        check(command(lazy, {"push", "2"}) == 0 && command(first, {"last"}) == 2, "first Lazy delivery");
        check(command(lazy, {"loan", "3"}) == 0, "pending loan before exit");
        (void)manager.command(first, {"crash"}, control::Clock::now() + crash_command_timeout);
        check(eventually([&] {
            return command(lazy, {"subscriber-count"}) == 0;
        }), "confirmed reader exit retires Lazy allocation");
        const auto successor = start({"sub", "lazy/handoff"});
        check(eventually([&] {
            return command(lazy, {"subscriber-count"}) == 1;
        }), "replacement Lazy demand");
        check(command(lazy, {"commit"}) == invalid_loan, "old loan must fail");
        check(command(successor, {"last"}) == no_published_data, "old generation was replayed");
        check(command(lazy, {"loan", "4"}) == 0 && command(lazy, {"commit"}) == 0, "reuse original Publisher");
        check(command(successor, {"last"}) == 4 && command(successor, {"count"}) == 2, "handoff continuity");
        check(bool(manager.stop_module(successor, control::Clock::now() + shutdown_timeout)), "stop Lazy reader");
        check(bool(manager.stop_module(lazy, control::Clock::now() + shutdown_timeout)), "stop Lazy writer");

        // Real Host control dispatchers must survive both grouped release bursts
        // and confirmed owner death. Keep an independent data path as the oracle.
        auto load_writer = start({"pub", "load/independent", "2", "8192"});
        auto load_reader = start({"sub", "load/independent"});
        for (std::size_t index = 0; index < topology_readers; ++index) {
            check(command(load_reader, {"hold-callback", "load/shared"}) == 0, "register fan-out reader");
        }
        for (std::size_t index = 0; index < topology_publishers; ++index) {
            check(command(load_writer, {"hold-publisher", "load/shared"}) == 0, "register fan-out publisher");
        }
        check(command(load_writer, {"clear-publishers"}) == 0, "16 by 128 release ACK");
        check(command(load_writer, {"push", "31"}) == 0, "independent publication after release burst");
        check(eventually([&] { return command(load_reader, {"last"}) == 31; }),
              "release burst must not disconnect the reader Host");
        check(command(load_reader, {"clear-and-subscribe", "load/replacement"}) == 0,
              "clear fan-out and immediately register again");

        auto exiting_writer = start({"pub", "exit/base", "2", "8192"});
        for (std::size_t index = 0; index < exit_topics; ++index) {
            const auto topic = "exit/topic" + std::to_string(index);
            check(command(load_reader, {"hold-callback", topic}) == 0, "register exit observer");
            check(command(exiting_writer, {"hold-publisher", topic}) == 0, "register exit source");
        }
        (void)manager.command(exiting_writer, {"crash"}, control::Clock::now() + crash_command_timeout);
        check(eventually([&] { return manager.inspect(exiting_writer)->state == ModuleState::Failed; }),
              "large Topic owner must actually exit");
        check(command(load_writer, {"push", "32"}) == 0, "unrelated publisher survives owner death");
        check(eventually([&] { return command(load_reader, {"last"}) == 32; }),
              "large Topic exit must preserve another Topic on the same reader Host");
        check(command(load_reader, {"clear-and-subscribe", "exit/replacement"}) == 0,
              "reuse registrations after large owner exit");
        check(bool(manager.stop_module(load_writer, control::Clock::now() + shutdown_timeout)), "stop load writer");
        check(bool(manager.stop_module(load_reader, control::Clock::now() + shutdown_timeout)), "stop load reader");
        for (const auto& module :
             {subscriber, history_subscriber, new_only_subscriber, secondary_publisher, restarted}) {
            check(bool(manager.stop_module(module, control::Clock::now() + shutdown_timeout)), "stop helper");
        }

        std::cout << "message_bus module integration passed\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
