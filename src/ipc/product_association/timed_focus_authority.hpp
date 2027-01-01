#pragma once
#include "trusted_focus_gate.hpp"
#include "settings_control/settings_control.hpp"
#include <chrono>
#include <condition_variable>
#include <thread>

namespace hagemi::ipc::product_association {

template<class> class TimedAssociationHostOwner;

enum class AssociationSettingsMode { ExternalFixture, ExplicitBoundLease };

// Offline-only coordinator. The trusted clock is borrowed and must outlive
// this object. All external calls must finish before destruction. Sampling
// and gate calls share one mutex: concurrent observations and timer ticks
// cannot reorder clock reads. Provider execution never holds that mutex.
class TimedFocusAuthority {
public:
    static constexpr auto kPollInterval = std::chrono::milliseconds(25);

    TimedFocusAuthority(ai::ProviderWorkerSession& worker,
                        const IFocusClock& clock, bool isolated_fixture_enabled = false,
                        AssociationSettingsMode mode = AssociationSettingsMode::ExternalFixture)
        : worker_(worker), gate_(worker), dispatcher_(worker, isolated_fixture_enabled), clock_(clock),
          fixture_enabled_(isolated_fixture_enabled), mode_(mode),
          timer_([this]{ timer_loop(); }) {
        if(mode_==AssociationSettingsMode::ExplicitBoundLease) {
            std::lock_guard<std::mutex> lock(mutex_);
            deny_settings_locked();
        }
    }
    ~TimedFocusAuthority() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            gate_.invalidate(0, clock_.now_ms());
            if(mode_==AssociationSettingsMode::ExplicitBoundLease) deny_settings_locked();
        }
        wake_.notify_all();
        timer_.join();
    }
    TimedFocusAuthority(const TimedFocusAuthority&) = delete;
    TimedFocusAuthority& operator=(const TimedFocusAuthority&) = delete;

    FocusDecision observe(const FocusObservation& sample) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now=clock_.now_ms();
        if (stopping_ || !fixture_enabled_) return FocusDecision::Denied;
        if(!settings_current_locked(now)) {
            // Denied observations must still advance the ordered watermark;
            // a pre-reload sample cannot later act as fresh evidence.
            gate_.invalidate(sample.sequence,now);
            return FocusDecision::Denied;
        }
        return gate_.observe(sample, now);
    }
    void invalidate(std::uint64_t sequence) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now=clock_.now_ms();
        (void)settings_current_locked(now);
        gate_.invalidate(sequence, now);
    }
    pr::RuntimeAuthorityStamp current_stamp(std::uint64_t session,
                                           std::uint64_t revision) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now=clock_.now_ms();
        return (stopping_ || !fixture_enabled_ || !settings_current_locked(now)) ? pr::RuntimeAuthorityStamp{} :
            gate_.current_stamp(session, revision, now);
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
        const auto now=clock_.now_ms();
        return !stopping_ && fixture_enabled_ && settings_current_locked(now) && gate_.allows(request, now);
    }
    // Explicit, owner-thread only reload; the existing Worker reads the real
    // isolated settings store and revokes the previous generation first.
    // Borrowed Worker must have no other config/context mutator while this
    // authority owns it. No I/O occurs on observe/dispatch/poll from reload.
    ai::WorkerReloadStatus reload_settings(std::uint64_t ttl_ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(stopping_||!fixture_enabled_||mode_!=AssociationSettingsMode::ExplicitBoundLease)
            return ai::WorkerReloadStatus::Disabled;
        const auto start=clock_.now_ms();
        gate_.invalidate(0,start);
        deny_settings_locked();
        if(!sample_settings_clock(start)||!ttl_ms||ttl_ms>10000||
           ttl_ms>(std::numeric_limits<std::uint64_t>::max)()-start)
            return ai::WorkerReloadStatus::RuntimeRejected;
        const auto result=worker_.reload();
        const auto after=clock_.now_ms();
        if(!sample_settings_clock(after)||after>=start+ttl_ms) {
            deny_settings_locked();return ai::WorkerReloadStatus::RuntimeRejected;
        }
        if(result==ai::WorkerReloadStatus::Applied)settings_deadline_=start+ttl_ms;
        return result;
    }
private:
    template<class> friend class TimedAssociationHostOwner;
    // Aggregate-only in-process publication. The borrowed Worker never
    // rereads disk through this path, and still creates its own stamp.
    ai::WorkerReloadStatus publish_shared(const settings_control::Snapshot& snapshot,
                                           std::uint64_t deadline){
        std::lock_guard<std::mutex> lock(mutex_);
        if(stopping_||!fixture_enabled_||mode_!=AssociationSettingsMode::ExplicitBoundLease)
            return ai::WorkerReloadStatus::Disabled;
        const auto start=clock_.now_ms();
        gate_.invalidate(0,start);
        if(!deny_settings_locked()||!sample_settings_clock(start)||start>=deadline||deadline-start>10000)
            return ai::WorkerReloadStatus::RuntimeRejected;
        if(!snapshot.generation||snapshot.generation<=shared_generation_)
            return ai::WorkerReloadStatus::RuntimeRejected;
        shared_generation_=snapshot.generation;
        if(!snapshot.ok||snapshot.fallback||snapshot.error!=app_settings::SettingsStatus::Ok)
            return ai::WorkerReloadStatus::SettingsUnavailable;
        const auto result=worker_.publish_shared(snapshot.settings);
        const auto after=clock_.now_ms();
        if(!sample_settings_clock(after)||after>=deadline){
            (void)deny_settings_locked();return ai::WorkerReloadStatus::RuntimeRejected;
        }
        if(result==ai::WorkerReloadStatus::Applied)settings_deadline_=deadline;
        return result;
    }
    bool revoke_shared(){
        std::lock_guard<std::mutex> lock(mutex_);
        gate_.invalidate(0,clock_.now_ms());
        return deny_settings_locked();
    }

    bool sample_settings_clock(std::uint64_t now) noexcept {
        if(!now||now<settings_highwater_)settings_clock_fault_=true;
        if(now>settings_highwater_)settings_highwater_=now;
        return !settings_clock_fault_;
    }
    bool deny_settings_locked() noexcept {
        settings_deadline_=0;
        try{return worker_.revoke();}catch(...){return false;}
    }
    bool settings_current_locked(std::uint64_t now) {
        if(mode_!=AssociationSettingsMode::ExplicitBoundLease)return true;
        const bool valid=sample_settings_clock(now)&&settings_deadline_&&now<settings_deadline_;
        if(!valid&&settings_deadline_) {
            gate_.invalidate(0,now);
            deny_settings_locked();
        }
        return valid;
    }
    void timer_loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!wake_.wait_for(lock, kPollInterval, [this]{ return stopping_; })) {
            const auto now=clock_.now_ms();
            if(settings_current_locked(now))(void)gate_.tick(now);
        }
    }
    ai::ProviderWorkerSession& worker_;
    TrustedFocusGate gate_;
    OfflineAssociationDispatcher dispatcher_;
    const IFocusClock& clock_;
    const bool fixture_enabled_;
    const AssociationSettingsMode mode_;
    std::uint64_t settings_deadline_=0,settings_highwater_=0,shared_generation_=0;
    bool settings_clock_fault_=false;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    // Last member: the worker thread can touch only initialized state.
    std::thread timer_;
};
} // namespace hagemi::ipc::product_association
