#pragma once
#include "trusted_focus_gate.hpp"
#include <chrono>
#include <condition_variable>
#include <thread>

namespace hagemi::ipc::product_association {

// Offline-only coordinator. The trusted clock is borrowed and must outlive
// this object. All external calls must finish before destruction. Sampling
// and gate calls share one mutex: concurrent observations and timer ticks
// cannot reorder clock reads. Provider execution never holds that mutex.
class TimedFocusAuthority {
public:
    static constexpr auto kPollInterval = std::chrono::milliseconds(25);

    TimedFocusAuthority(ai::ProviderWorkerSession& worker,
                        const IFocusClock& clock, bool isolated_fixture_enabled = false)
        : gate_(worker), dispatcher_(worker, isolated_fixture_enabled), clock_(clock),
          fixture_enabled_(isolated_fixture_enabled),
          timer_([this]{ timer_loop(); }) {}
    ~TimedFocusAuthority() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            gate_.invalidate(0, clock_.now_ms());
        }
        wake_.notify_all();
        timer_.join();
    }
    TimedFocusAuthority(const TimedFocusAuthority&) = delete;
    TimedFocusAuthority& operator=(const TimedFocusAuthority&) = delete;

    FocusDecision observe(const FocusObservation& sample) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || !fixture_enabled_) return FocusDecision::Denied;
        return gate_.observe(sample, clock_.now_ms());
    }
    void invalidate(std::uint64_t sequence) {
        std::lock_guard<std::mutex> lock(mutex_);
        gate_.invalidate(sequence, clock_.now_ms());
    }
    pr::RuntimeAuthorityStamp current_stamp(std::uint64_t session,
                                           std::uint64_t revision) {
        std::lock_guard<std::mutex> lock(mutex_);
        return (stopping_ || !fixture_enabled_) ? pr::RuntimeAuthorityStamp{} :
            gate_.current_stamp(session, revision, clock_.now_ms());
    }
    DispatchStatus dispatch(SuggestionRole role, std::string_view framed,
                            const ph::CancelToken& cancel, std::string& reply) {
        ph::wipe_string(reply);
        if (!fixture_enabled_ || role != SuggestionRole::AuthorizedSuggestion)
            return DispatchStatus::Disabled;
        Request request;
        struct Wipe { Request& r; ~Wipe(){ ph::wipe_string(r.pinyin); } } wipe{request};
        if (!decode_request(role, framed, request))
            return DispatchStatus::InvalidRequest;
        if (!allows(request)) return DispatchStatus::Stale;
        const auto result = dispatcher_.dispatch(role, framed, cancel, reply);
        if (!allows(request)) {
            ph::wipe_string(reply);
            return DispatchStatus::Stale;
        }
        return result;
    }
    // Current authority, sampled under the same lock as the timer.
    bool allows(const Request& request) {
        std::lock_guard<std::mutex> lock(mutex_);
        return !stopping_ && fixture_enabled_ && gate_.allows(request, clock_.now_ms());
    }
private:
    void timer_loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!wake_.wait_for(lock, kPollInterval, [this]{ return stopping_; })) {
            (void)gate_.tick(clock_.now_ms());
        }
    }
    TrustedFocusGate gate_;
    OfflineAssociationDispatcher dispatcher_;
    const IFocusClock& clock_;
    const bool fixture_enabled_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    // Last member: the worker thread can touch only initialized state.
    std::thread timer_;
};
} // namespace hagemi::ipc::product_association
