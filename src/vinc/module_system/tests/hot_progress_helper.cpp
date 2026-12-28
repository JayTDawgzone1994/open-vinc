#include "dispatch_probe.hpp"
#include <vinc/module/base_module.hpp>
#include <vinc_messages/Frame.hpp>
#include <atomic>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
using Publisher = message_bus::Publisher<Frame>;
using Subscriber = message_bus::Subscriber<Frame>;
using Clock = std::chrono::steady_clock;
constexpr message_bus::PublisherOptions options{.slots = 8, .max_message_bytes = 8192};
constexpr std::uint64_t backlog = 4;
constexpr std::uint64_t minimum_turns = 64;
constexpr std::uint64_t missed_publications = 3;
constexpr auto gate_timeout = 8s;
constexpr auto stop_check_interval = 1ms;
constexpr std::int32_t command_reply = 42;

// One test instance per Host. The probe only observes the last subscription.
const message_bus::detail::SubscriberCore* peer_core = nullptr;
std::atomic<std::size_t> peer_checks{0};

void check(bool ok, const char* reason) {
    if (!ok) {
        std::cerr << reason << std::endl;
        throw std::runtime_error(reason);
    }
}

template<class T>
auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

void publish(Publisher& publisher, std::uint64_t sequence) {
    auto message = make_message<Frame>();
    message->data().sequence = sequence;
    check(take(publisher.push(*message)) == message_bus::PublishStatus::Published, "push failed");
}

class HotProgress final : public BaseModule<RunMode::Manual> {
    std::uint32_t workers_ = 0;
    std::optional<Publisher> hot_;
    std::optional<Publisher> peer_;
    std::vector<Subscriber> subscriptions_;
    rpc::RpcClient<Frame, Frame> client_;
    std::thread::id pump_thread_;
    std::atomic<bool> param_seen_{false};
    std::atomic<bool> reply_seen_{false};
    std::atomic<std::uint64_t> received_{0};
    std::atomic<bool> active_{false};
    std::atomic<bool> released_{false};

    // Only the hot Topic updates these fields, even with two workers.
    std::uint64_t turns_ = 0;
    std::uint64_t sent_ = 0;
    Clock::time_point next_miss_;
    bool ready_ = false;

    void check_control_thread() const {
        check(std::this_thread::get_id() == pump_thread_, "control callback left pump caller");
    }

    void register_controls() {
        take(context.param.register_param("progress", std::int32_t{0}));
        take(context.param.set("progress", std::int32_t{0}));
        take(context.param.on_change([this](const param::ParamMap& values) {
            check_control_thread();
            if (std::get<std::int32_t>(values.at("contextNode.progress").value) == 1) {
                param_seen_ = true;
            }
        }));
        take(context.register_rpc<Frame, Frame>("echo", [this](const Frame& request, Frame& response) {
            check_control_thread();
            response.data().sequence = request.data().sequence.get();
            return rpc::RpcStatus::success();
        }));
        client_ = take(context.rpc_client<Frame, Frame>("contextNode.echo", [this](auto reply) {
            check_control_thread();
            auto result = take(std::move(reply));
            check(result.response->data().sequence.get() == command_reply, "wrong RPC response");
            check(!reply_seen_.exchange(true), "duplicate RPC response");
        }));
    }

    void advance_peer() {
        // Require steady rescans before dropping a wake. Space successive
        // commits by progress and elapsed time, with no producer sleep.
        if (received_ != sent_ || turns_ < minimum_turns || peer_checks < 2 || Clock::now() < next_miss_) {
            return;
        }
        if (sent_ < missed_publications) {
            auto loan = take(peer_->get_next());
            check(loan.available(), "no peer loan");
            ++sent_;
            loan->data().sequence = sent_;
            auto& drop = message_bus::detail::testing::drop_next_publication_wake;
            drop = true;
            take(peer_->commit(loan));
            check(!drop, "peer wake was not intercepted");
            next_miss_ = Clock::now() + config::module_pump_idle_interval;
            return;
        }

        ready_ = true;
        std::cout << "hot-peer-ready" << std::endl;
    }

    void on_hot(std::unique_ptr<Frame> message) {
        check(!active_.exchange(true), "overlapping hot callbacks");
        check(!released_, "new callback after stop");
        ++turns_;
        check(message->data().sequence.get() == turns_, "hot gap or replay");
        // Replace every consumed item before permitting the peer or control
        // phase to advance. The queue never drains and cannot grow unbounded.
        publish(*hot_, turns_ + backlog);
        if (!ready_) {
            advance_peer();
        } else if (param_seen_ && reply_seen_) {
            std::cout << "hot-callback-held" << std::endl;
            const auto until = Clock::now() + gate_timeout;
            while (context.living() && Clock::now() < until) {
                std::this_thread::sleep_for(stop_check_interval);
            }
            check(!context.living(), "stop did not reach active callback");
            released_ = true;
        }
        active_ = false;
    }

public:
    HotProgress() : BaseModule("contextNode") {}

    Result<void> on_start(const std::vector<std::string>& args) override {
        if (args.at(0) == "readiness-hot-one") {
            workers_ = 1;
        } else if (args.at(0) == "readiness-hot-two") {
            workers_ = 2;
        } else {
            check(args.at(0) == "readiness-hot-serial", "unknown hot case");
        }
        register_controls();
        hot_.emplace(take(context.advertise<Frame>("progress/hot", options)));
        peer_.emplace(take(context.advertise<Frame>("progress/peer", options)));
        subscriptions_.push_back(take(context.subscribe<Frame>("progress/hot", [this](auto message) {
            on_hot(std::move(message));
        })));
        while (subscriptions_.size() < config::module_topic_scan_batch_size) {
            auto topic = "progress/idle" + std::to_string(subscriptions_.size());
            subscriptions_.push_back(take(context.subscribe<Frame>(topic, [](std::unique_ptr<Frame>) {
                throw std::runtime_error("unexpected idle delivery");
            })));
        }
        subscriptions_.push_back(take(context.subscribe<Frame>("progress/peer", [this](std::unique_ptr<Frame> message) {
            const auto expected = ++received_;
            check(message->data().sequence.get() == expected, "missed peer sequence or replay");
        })));
        peer_core = message_bus::detail::DispatchAccess::core(subscriptions_.back()).get();
        return {};
    }

    Result<void> main() override {
        pump_thread_ = std::this_thread::get_id();
        take(context.pumpOnce());
        peer_checks = 0;
        for (std::uint64_t sequence = 1; sequence <= backlog; ++sequence) {
            publish(*hot_, sequence);
        }
        next_miss_ = Clock::now() + config::module_pump_idle_interval;
        return context.pumpLoop({.topic_workers = workers_});
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string>) override {
        check_control_thread();
        check(received_ == missed_publications, "control woke the missed peer");
        take(context.param.set("progress", std::int32_t{1}));
        auto request = make_message<Frame>();
        request->data().sequence = command_reply;
        take(client_.call(*request));
        return command_reply;
    }

    Result<void> on_stop() override {
        check(released_ && !active_, "on_stop preceded callback release");
        check(received_ == missed_publications && param_seen_ && reply_seen_, "incomplete control or peer work");
        std::cout << "workers=" << workers_ << " hot=" << turns_ << " missed=" << sent_
                  << " delivered=" << received_ << " peer_checks=" << peer_checks << std::endl;
        return {};
    }
};
}

namespace vinc::message_bus::detail::testing {
void before_dispatch(DispatchPoint point, const SubscriberCore* core) {
    if (point == DispatchPoint::Check && core == peer_core) {
        ++peer_checks;
    }
}
}

REGISTER_MODULE(HotProgress, "contextTest")
