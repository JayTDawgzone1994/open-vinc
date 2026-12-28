    // Historical pre-stage-three policy, only in the isolated cost executable.
    // Current tick takes two scheduling arguments: always allow deferred retry
    // and ignore runnable backlog, matching the former once-per-wait scan.
    void monitor(std::stop_token token) {
        while (!token.stop_requested()) {
            test::control_wakeup::pass_started(true, Clock::now() + supervisor_poll_interval);
            bool ignored_runnable = false;
            supervise_pass(true, ignored_runnable);
            test::control_wakeup::before_wait();
            std::unique_lock registry_lock(mutex);
            const auto status = wake.wait_for(registry_lock, supervisor_poll_interval);
            test::control_wakeup::after_wait(status);
        }
    }
