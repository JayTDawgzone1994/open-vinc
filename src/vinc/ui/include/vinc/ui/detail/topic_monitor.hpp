#pragma once

// Framework integration: only the module main thread calls poll(). HTTP workers
// enqueue one bounded query; they never invoke Context or callbacks.
#include <vinc/module/context.hpp>
#include <vinc/ui/detail/query.hpp>
#include <memory>
#include <string>

namespace vinc::ui::detail {
class TopicMonitor {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    explicit TopicMonitor(Context& context);
    ~TopicMonitor();
    void poll();
    Result<std::string> read(const Query& query);
    void stop();
};
}
