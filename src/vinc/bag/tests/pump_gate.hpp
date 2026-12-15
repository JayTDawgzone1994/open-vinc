#pragma once
#include <vinc/osal/path.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace vinc::bag::test {
// Test Plugin only. Hold a copied image outside Reader protection while the
// publisher laps the cursor. The pump thread owns both arming and waiting.
class PumpGate {
    std::filesystem::path root_;

public:
    Result<std::int32_t> arm(const std::string& path) {
        auto root = osal::path_from_utf8(path);
        if (!root) {
            return std::unexpected(root.error());
        }

        root_ = std::move(*root);
        return 0;
    }

    void before_enqueue() {
        if (root_.empty()) {
            return;
        }

        constexpr auto timeout = std::chrono::seconds{10};
        constexpr auto interval = std::chrono::milliseconds{10};
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::ofstream(root_ / "holding").close();
        while (!std::filesystem::exists(root_ / "release")) {
            if (std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error("Recorder test gate timeout");
            }
            std::this_thread::sleep_for(interval);
        }
        root_.clear();
    }
};
}
