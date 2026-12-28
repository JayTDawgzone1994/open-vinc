#include <vinc/module/base_module.hpp>
#include <vinc_messages/Frame.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace {
using namespace vinc;
using namespace std::chrono_literals;
using Loan = message_bus::ReadLoan<Frame>;
using Subscriber = message_bus::LoanedSubscriber<Frame>;
constexpr auto gate_limit = 20s;
constexpr message_bus::PublisherOptions options{
    .slots = 2, .max_message_bytes = 8192, .reader_wait_timeout = 0ms};

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << std::endl;
        throw std::runtime_error(message);
    }
}

template<class T> auto take(Result<T> result) {
    if (!result) {
        throw std::runtime_error(error_to_string(result.error()));
    }

    if constexpr (!std::is_void_v<T>) {
        return std::move(*result);
    }
}

class DedicatedPeer final : public BaseModule<RunMode::FrameworkLoop> {
    std::optional<message_bus::Publisher<Frame>> writer_;
    std::optional<Subscriber> front_;
    std::optional<Subscriber> rear_;
    std::mutex gate_mutex_;
    std::condition_variable gate_;
    bool released_ = false;
    std::atomic<bool> holding_ = false;
    std::atomic<bool> other_topic_ = false;
    std::atomic<int> completed_ = 0;
    std::uint64_t first_instance_ = 0;
    // Param, RPC and Shell only run on the control thread.
    rpc::RpcClient<Frame, Frame> client_;
    bool param_seen_ = false;
    bool rpc_seen_ = false;

    void receive_front(const Loan& loan) {
        check(loan.publisher_name() == "front" && loan.topic_name() == "!front/image", "wrong front endpoint");
        const auto data = loan.data();
        const auto sequence = data.sequence.get();
        if (sequence == 1) {
            check(completed_ == 0, "replayed an old sample or reentered first callback");
            first_instance_ = loan.publisher_instance();
            holding_ = true;
            // The parent either releases this gate or deliberately lets the
            // supervisor kill the stalled child. on_stop cannot release it.
            std::unique_lock lock(gate_mutex_);
            check(gate_.wait_for(lock, gate_limit, [this] { return released_; }), "reader gate timed out");
            check(data.sequence.get() == sequence, "active loan changed after writer exit");
            auto owned = take(loan.copy());
            check(owned->publisher_instance() == first_instance_ && owned->data().sequence.get() == sequence,
                  "copy lost the original generation");
            holding_ = false;
        } else {
            check(sequence == 4 && completed_ == 1 && !holding_, "out-of-order or overlapping front delivery");
            check(loan.publisher_instance() != first_instance_, "replacement kept old Publisher identity");
        }

        ++completed_;
    }

    void register_controls() {
        take(context.param.register_param("stage", std::int32_t{0}));
        take(context.param.on_change([this](const param::ParamMap& values) {
            if (holding_ && std::get<std::int32_t>(values.at("reader.stage").value) == 1) {
                param_seen_ = true;
            }
        }));
        take(context.register_rpc<Frame, Frame>("probe", [this](const Frame& request, Frame& response) {
            check(holding_, "RPC request missed the active loan");
            response.data().sequence = request.data().sequence.get();
            return rpc::RpcStatus::success();
        }));
        client_ = take(context.rpc_client<Frame, Frame>("reader.probe", [this](auto reply) {
            auto response = take(std::move(reply));
            rpc_seen_ = holding_ && response.response->data().sequence.get() == 1;
        }));
    }

public:
    DedicatedPeer() : BaseModule("reader", {.topic_workers = 2}) {
    }

    Result<std::string> on_name(std::vector<std::string>& args) override {
        return args.at(0);
    }

    Result<void> on_start(const std::vector<std::string>&) override {
        if (get_module_name() != "reader") {
            writer_.emplace(take(context.advertise<Frame>("!reader/image", options)));
            return {};
        }

        register_controls();
        front_.emplace(take(context.subscribe_loaned<Frame>("!front/image", [this](const Loan& loan) {
            receive_front(loan);
        })));
        rear_.emplace(take(context.subscribe_loaned<Frame>("!rear/image", [this](const Loan& loan) {
            check(holding_ && loan.publisher_name() == "rear" && loan.data().sequence.get() == 1,
                  "other Publisher of image did not progress beside the held loan");
            other_topic_ = true;
        })));
        return {};
    }

    Result<vinc::CommandReply> module_interface(std::vector<std::string> args) override {
        const auto& command = args.at(0);
        if (writer_) {
            if (command == "timeouts") {
                return static_cast<std::int32_t>(writer_->stats().reader_timeouts);
            }

            auto message = make_message<Frame>();
            message->data().sequence = std::stoul(command);
            const auto result = take(writer_->push(*message));
            check(result == message_bus::PublishStatus::Published ||
                  result == message_bus::PublishStatus::ReaderTimeout, "unexpected writer status");
            return result == message_bus::PublishStatus::Published ? 1 : 0;
        }

        if (command == "holding") {
            return holding_ ? 1 : 0;
        }
        if (command == "check-control") {
            auto closed = front_->close();
            check(!closed && closed.error().is(message_bus::ErrorCode::OperationInProgress),
                  "close from another thread must leave active registration intact");
            take(context.param.set("stage", std::int32_t{1}));
            auto request = make_message<Frame>();
            request->data().sequence = 1;
            take(client_.call(*request));
            return 1;
        }
        if (command == "progress") {
            return holding_ && other_topic_ && param_seen_ && rpc_seen_ ? 1 : 0;
        }
        if (command == "release") {
            std::lock_guard lock(gate_mutex_);
            released_ = true;
            gate_.notify_all();
            return 1;
        }

        check(command == "completed", "unknown fixture command");
        return completed_.load();
    }

    Result<void> on_stop() override {
        check(!holding_, "on_stop overlapped a read callback");
        return {};
    }
};
}
REGISTER_MODULE(DedicatedPeer, "dedicatedPeer")
