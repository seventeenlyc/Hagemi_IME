#pragma once
#ifdef _WIN32
#include "windows_product_launcher.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <thread>

namespace hagemi::ipc::product_worker {

// Last observed backend state, never a live authorization or suggestion
// capability. The production endpoint still accepts only OFF/status/revoke/stop.
enum class BackendState { Starting, LastOffProof, Faulted, Stopped };

// Explicitly constructed only by a backend owner. All process/pipe operations
// execute on the single joined thread; there is no normal server or UI call
// site yet. Destruction/stop join is for the backend owner, never key callbacks.
class ProductWorkerBackend final {
public:
    ProductWorkerBackend() : thread_([this] { run(); }) {}
    ~ProductWorkerBackend() { request_shutdown(); thread_.join(); }
    ProductWorkerBackend(const ProductWorkerBackend&) = delete;
    ProductWorkerBackend& operator=(const ProductWorkerBackend&) = delete;

    BackendState state() const noexcept { return state_.load(); }
    bool launch_refused() const noexcept { return launch_refused_.load(); }
    std::uint64_t off_proofs() const noexcept { return proofs_.load(); }
    std::uint64_t acknowledged_revoke() const noexcept { return ack_.load(); }

    // Queue/coalesce only; no caller thread does process/pipe I/O.
    // A zero result means the request was not admitted.
    std::uint64_t request_revoke() {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto s=state_.load();
        if (stopping_ || s==BackendState::Faulted || s==BackendState::Stopped ||
            requested_==(std::numeric_limits<std::uint64_t>::max)()) return 0;
        ++requested_;
        wake_.notify_one();
        return requested_;
    }
    void request_shutdown() {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_=true;
        wake_.notify_one();
    }

private:
    void run() noexcept {
        try {
            auto connection=ProductWorkerConnection::launch();
            if (!connection) { launch_refused_=true; state_=BackendState::Faulted; return; }
            proofs_=1; // launch verified exact OFF reply
            state_=BackendState::LastOffProof;
            for (;;) {
                bool stop=false;
                std::uint64_t want=0;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    // Existing Worker closes after a 5 s idle read. A 500 ms
                    // nominal heartbeat is not a hard scheduling guarantee.
                    wake_.wait_for(lock,std::chrono::milliseconds(500),[this] {
                        return stopping_ || requested_!=ack_.load();
                    });
                    stop=stopping_;
                    want=requested_;
                }
                // No I/O while holding mutex_. A failed exchange closes the
                // owned connection and fails closed; no auto-restart.
                if (stop) {
                    const bool revoked=connection->revoke();
                    if (revoked) ack_=want;
                    const bool clean=revoked && connection->stop();
                    state_=clean ? BackendState::Stopped : BackendState::Faulted;
                    return;
                }
                if (want!=ack_.load()) {
                    if (!connection->revoke()) { state_=BackendState::Faulted; return; }
                    ack_=want;
                }
                if (!connection->status_off()) { state_=BackendState::Faulted; return; }
                if (proofs_.load()==(std::numeric_limits<std::uint64_t>::max)()) {
                    state_=BackendState::Faulted; return;
                }
                ++proofs_;
            }
        } catch (...) { state_=BackendState::Faulted; }
    }

    std::atomic<bool> launch_refused_{false};
    std::atomic<BackendState> state_{BackendState::Starting};
    std::atomic<std::uint64_t> proofs_{0},ack_{0};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_=false;
    std::uint64_t requested_=0;
    // Last member: all state exists before the backend thread starts.
    std::thread thread_;
};
} // namespace hagemi::ipc::product_worker
#endif
