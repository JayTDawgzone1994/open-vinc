#pragma once
#include <vinc/control_api/error.hpp>
#include <memory>

namespace vinc {
class Context;

namespace control_api {
// One owner on the Manual pump thread. stop joins all internal workers
// before returning so no management request can outlive its Context.
class Service {
public:
    Service();
    ~Service();
    Result<void> start(Context&);
    Result<void> poll();
    Result<void> stop();
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
}
