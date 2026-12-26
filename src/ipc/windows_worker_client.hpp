#pragma once
#ifdef _WIN32
#include "ai_worker/privacy_guard.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace hagemi::ipc {
// Owned by the host server, not by a synchronous TSF key-event callback.
// One private child per request; bounded latest-wins queue. No network or logs.
class WindowsWorkerClient final {
public:
    struct Result {
        std::uint64_t seq{}, epoch{};
        std::vector<std::string> candidates;
    };
    explicit WindowsWorkerClient(std::filesystem::path trusted_worker_exe);
    ~WindowsWorkerClient();
    WindowsWorkerClient(const WindowsWorkerClient&) = delete;
    WindowsWorkerClient& operator=(const WindowsWorkerClient&) = delete;
    // Caller must positively classify context and opt in to local suggestions.
    // On busy mutex, return false immediately; normal IME path continues.
    bool try_submit(std::uint64_t seq, std::uint64_t epoch,
                    const std::string& pinyin,
                    const ai::InputPrivacyContext& context,
                    bool enabled);
    // May be called on focus change, sensitive/unknown context, or cancelled input.
    void cancel() noexcept;
    std::optional<Result> try_take();
private:
    struct Job {
        std::uint64_t serial{}, seq{}, epoch{};
        std::string pinyin;
    };
    std::optional<Result> run_one(const Job& job);
    void run();
    std::filesystem::path exe_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<Job> pending_;
    std::optional<Result> ready_;
    std::uint64_t ready_serial_ = 0;
    std::atomic<std::uint64_t> serial_{0};
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};
}
#endif
