#pragma once
#include "worker_protocol.hpp"
#include <optional>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <thread>

namespace hagemi::ipc::product_worker {

// Last observed backend state, never a live authorization or suggestion
// capability. Explicit nonsecret intent observations are separate from OFF.
enum class BackendState { Starting, LastOffProof, Faulted, Stopped };

// Explicitly constructed only by a backend owner. All process/pipe operations
// execute on the single joined thread; there is no normal server or UI call
// site yet. Destruction/stop join is for the backend owner, never key callbacks.
template<class Connection, class Clock=std::chrono::steady_clock>
class ProductWorkerBackendOwner final {
public:
    ProductWorkerBackendOwner() : thread_([this] { run(); }) {}
    ~ProductWorkerBackendOwner() { request_shutdown(); thread_.join(); }
    ProductWorkerBackendOwner(const ProductWorkerBackendOwner&) = delete;
    ProductWorkerBackendOwner& operator=(const ProductWorkerBackendOwner&) = delete;

    BackendState state() const noexcept { return state_.load(); }
    bool launch_refused() const noexcept { return launch_refused_.load(); }
    std::uint64_t off_proofs() const noexcept { return proofs_.load(); }
    std::uint64_t acknowledged_revoke() const noexcept { return ack_.load(); }

    // Read-only observations are short-lived indications of the last explicit
    // query, never configuration authority or a heartbeat renewal. Requesting
    // another observation immediately invalidates the preceding ticket.
    static constexpr auto kIntentLifetime=std::chrono::milliseconds(2000);
    std::uint64_t request_intent_refresh() {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_intent_locked();
        const auto s=state_.load();
        if(stopping_||s==BackendState::Faulted||s==BackendState::Stopped||
           intent_sequence_==(std::numeric_limits<std::uint64_t>::max)())return 0;
        intent_pending_=++intent_sequence_;
        wake_.notify_one();
        return intent_pending_;
    }
    std::optional<SettingsIntent> intent_observation(std::uint64_t ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!ticket||stopping_||state_.load()!=BackendState::LastOffProof||
           ticket!=intent_observed_||Clock::now()>=intent_expiry_)return std::nullopt;
        return intent_value_;
    }

    // Queue/coalesce only; no caller thread does process/pipe I/O.
    // A zero result means the request was not admitted.
    std::uint64_t request_revoke() {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_intent_locked();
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
        clear_intent_locked();
        wake_.notify_one();
    }

private:
    void clear_intent_locked() noexcept {
        intent_pending_=intent_observed_=0;
        intent_value_=SettingsIntent::Unavailable;
        intent_expiry_={};
    }
    void terminal(BackendState final_state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_intent_locked();
        state_=final_state;
    }
    void run() noexcept {
        try {
            auto connection=Connection::launch();
            if (!connection) { launch_refused_=true; terminal(BackendState::Faulted); return; }
            proofs_=1; // launch verified exact OFF reply
            state_=BackendState::LastOffProof;
            for (;;) {
                bool stop=false;
                std::uint64_t want=0,query=0;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    // Existing Worker closes after a 5 s idle read. A 500 ms
                    // nominal heartbeat is not a hard scheduling guarantee.
                    wake_.wait_for(lock,std::chrono::milliseconds(500),[this] {
                        return stopping_ || requested_!=ack_.load() || intent_pending_!=0;
                    });
                    stop=stopping_;
                    want=requested_;
                    query=intent_pending_;
                }
                // No I/O while holding mutex_. A failed exchange closes the
                // owned connection and fails closed; no auto-restart.
                if (stop) {
                    const bool revoked=connection->revoke();
                    if (revoked) ack_=want;
                    const bool clean=revoked && connection->stop();
                    terminal(clean ? BackendState::Stopped : BackendState::Faulted);
                    return;
                }
                if (want!=ack_.load()) {
                    if (!connection->revoke()) { terminal(BackendState::Faulted); return; }
                    ack_=want;
                }
                std::optional<SettingsIntent> intent;
                // Bound freshness from before the actual read, never receipt.
                const auto observed_at=Clock::now();
                if(query) {
                    intent=connection->settings_intent();
                    if(!intent) {terminal(BackendState::Faulted);return;}
                }
                if (!connection->status_off()) { terminal(BackendState::Faulted); return; }
                if (proofs_.load()==(std::numeric_limits<std::uint64_t>::max)()) {
                    terminal(BackendState::Faulted); return;
                }
                ++proofs_;
                if(query) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if(!stopping_&&intent_pending_==query&&requested_==ack_.load()) {
                        intent_pending_=0;
                        if(Clock::now()<observed_at+kIntentLifetime) {
                            intent_observed_=query;
                            intent_value_=*intent;
                            intent_expiry_=observed_at+kIntentLifetime;
                        }
                    }
                }
            }
        } catch (...) { terminal(BackendState::Faulted); }
    }

    std::atomic<bool> launch_refused_{false};
    std::atomic<BackendState> state_{BackendState::Starting};
    std::atomic<std::uint64_t> proofs_{0},ack_{0};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_=false;
    std::uint64_t requested_=0;
    std::uint64_t intent_sequence_=0,intent_pending_=0,intent_observed_=0;
    SettingsIntent intent_value_=SettingsIntent::Unavailable;
    typename Clock::time_point intent_expiry_{};
    // Last member: all state exists before the backend thread starts.
    std::thread thread_;
};
} // namespace hagemi::ipc::product_worker
