#pragma once
#include "offline_association_dispatcher.hpp"
#include <mutex>

namespace hagemi::ipc::product_association {

// These are in-process observations supplied by a trusted host adapter,
// never fields accepted from SuggestionRole frames or from model output.
enum class DesktopState { Unknown, NormalUnlocked, LockedOrSecure };
enum class FieldState { Unknown, OrdinaryText, Password, Sensitive };
enum class PrivacyState { Unknown, NormalWindow, PrivateWindow };

struct FocusObservation {
    std::uint64_t sequence = 0;
    std::uint64_t sampled_at_ms = 0; // same monotonic clock as the owner
    std::uint64_t focus_instance = 0; // strictly increasing after focus loss/revocation
    std::uint64_t session_id = 0;
    std::uint64_t revision_id = 0;
    DesktopState desktop = DesktopState::Unknown;
    FieldState field = FieldState::Unknown;
    PrivacyState privacy = PrivacyState::Unknown;
    bool explicit_association_permission = false;
};

inline constexpr std::uint64_t kFocusFreshnessMs = 1000;
enum class FocusDecision { Authorized, Denied, StaleObservation, ClockFault, WorkerFault };

// Backend-only synthetic adapter, no real focus observation or IPC parser.
// The worker remains the authoritative generation/expiry gate. This gate
// limits its authorized host context to positively classified fresh evidence.
// All mutation/validation is serialized; no provider execution under lock.
// The caller must use the gate before dispatch AND after every result, and
// invalidate on focus loss/lock/revoke, even when no request is pending.
class TrustedFocusGate {
public:
    // Exactly one gate owns the borrowed worker's host context; the worker
    // outlives it. All callbacks finish before destruction.
    explicit TrustedFocusGate(ai::ProviderWorkerSession& worker) : worker_(worker) { clear_locked(); }
    ~TrustedFocusGate() noexcept { clear_locked(); }
    TrustedFocusGate(const TrustedFocusGate&) = delete;
    TrustedFocusGate& operator=(const TrustedFocusGate&) = delete;

    FocusDecision observe(const FocusObservation& sample, std::uint64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!advance_clock(now)) return FocusDecision::ClockFault;
        // Sequence, sample time and all identity fields are meaningful only
        // within this one trusted observer lifetime. Never revive a replay.
        if (!sample.sequence || sample.sequence <= last_sequence_) {
            retire_locked(); return FocusDecision::StaleObservation;
        }
        last_sequence_ = sample.sequence;
        if (sample.sampled_at_ms < last_sample_time_ || sample.sampled_at_ms > now ||
            now - sample.sampled_at_ms >= kFocusFreshnessMs) {
            retire_locked(); return FocusDecision::StaleObservation;
        }
        last_sample_time_ = sample.sampled_at_ms;
        // Keep high-water marks even while inactive to reject focus/revision
        // rollback after an asynchronously delivered prior observation.
        if (!sample.focus_instance || sample.focus_instance <= retired_focus_ ||
            sample.focus_instance < highest_focus_ ||
            (sample.focus_instance == highest_focus_ &&
             (sample.session_id != highest_session_ || sample.revision_id < highest_revision_))) {
            retire_locked(); return FocusDecision::StaleObservation;
        }
        highest_focus_ = sample.focus_instance;
        highest_session_ = sample.session_id;
        highest_revision_ = sample.revision_id;
        if (sample.desktop != DesktopState::NormalUnlocked ||
            sample.field != FieldState::OrdinaryText ||
            sample.privacy != PrivacyState::NormalWindow ||
            !sample.explicit_association_permission || !sample.focus_instance ||
            !sample.session_id || !sample.revision_id) {
            retire_locked(); return FocusDecision::Denied;
        }
        // A trusted host must change focus_instance across focus loss.
        // Identical fresh evidence only renews its deadline. Once stale,
        // advance_clock invalidates first, so old stamps cannot revive.
        if (!active_ || sample.focus_instance != focus_ ||
            sample.session_id != session_ || sample.revision_id != revision_) {
            clear_locked();
            if (clock_fault_) return FocusDecision::WorkerFault;
            try {
                if (!worker_.update_host_context({sample.session_id,sample.revision_id,
                     true,pw::ContextAuthState::AuthorizedMinimal})) {
                    clear_locked(); return FocusDecision::WorkerFault;
                }
            } catch (...) {
                clear_locked(); return FocusDecision::WorkerFault;
            }
            active_=true; focus_=sample.focus_instance; session_=sample.session_id;
            revision_=sample.revision_id;
        }
        // Subtraction at validation avoids overflow near uint64_max.
        sampled_at_ = sample.sampled_at_ms;
        return FocusDecision::Authorized;
    }

    // A definite focus loss/lock/revocation arrives out of band, not from
    // request bytes. Revoke immediately without waiting for an expiry timer.
    void invalidate(std::uint64_t sequence, std::uint64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        (void)advance_clock(now);
        // Ordered watermark covers delayed observations sampled before this
        // event. A stale invalidation still denies, but cannot roll back.
        if (sequence > last_sequence_) last_sequence_ = sequence;
        if (now > last_sample_time_) last_sample_time_ = now;
        retire_locked();
    }

    // Called from a backend timer as well as on all request/result paths.
    // Caller supplies trusted monotonic time; clock rollback permanently
    // disables this gate until a new trusted observer is constructed.
    bool tick(std::uint64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        return advance_clock(now) && active_;
    }

    // Bind only current session/revision. The trusted caller obtains the
    // stamp here, never from a raw client or cached previous generation.
    pr::RuntimeAuthorityStamp current_stamp(std::uint64_t session,
                                             std::uint64_t revision,
                                             std::uint64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!advance_clock(now) || !active_ || session != session_ || revision != revision_)
            return {};
        try {
            const auto view=worker_.current_view();
            return view.enabled && view.stamp.complete() ? view.stamp : pr::RuntimeAuthorityStamp{};
        } catch (...) { clear_locked(); return {}; }
    }

    bool allows(const Request& request, std::uint64_t now) {
        const auto stamp=current_stamp(request.session_id,request.revision_id,now);
        return valid_request(request) && same_authority(stamp,request.stamp);
    }

private:
    bool advance_clock(std::uint64_t now) {
        if (clock_fault_ || (clock_initialized_ && now < last_now_)) {
            clock_fault_=true; clear_locked(); return false;
        }
        clock_initialized_=true; last_now_=now;
        if (active_ && (now < sampled_at_ || now-sampled_at_ >= kFocusFreshnessMs))
            clear_locked();
        return !clock_fault_;
    }
    void retire_locked() noexcept { retired_focus_ = highest_focus_; clear_locked(); }
    void clear_locked() noexcept {
        // Local denial is published even if the worker throws. The caller
        // still refuses dispatch/display; no stale permission is returned.
        active_=false; focus_=0; session_=0; revision_=0; sampled_at_=0;
        try { worker_.invalidate_host_context(); } catch (...) { clock_fault_=true; }
    }

    ai::ProviderWorkerSession& worker_;
    std::mutex mutex_;
    bool active_=false,clock_initialized_=false,clock_fault_=false;
    std::uint64_t last_now_=0,last_sequence_=0,last_sample_time_=0;
    std::uint64_t focus_=0,session_=0,revision_=0,sampled_at_=0;
    std::uint64_t highest_focus_=0,highest_session_=0,highest_revision_=0,retired_focus_=0;
};
// Offline fixture composition ensures the gate is applied around the
// actual request, not merely available for callers to forget to check.
// The authenticated role, monotonic clock and trusted observation source
// remain independent of the message. No production transport is enabled.
class IFocusClock {
public:
    virtual ~IFocusClock()=default;
    virtual std::uint64_t now_ms() const noexcept=0;
};
class FocusBoundOfflineDispatcher {
public:
    FocusBoundOfflineDispatcher(TrustedFocusGate& gate,
                                OfflineAssociationDispatcher& dispatcher,
                                const IFocusClock& clock)
        :gate_(gate),dispatcher_(dispatcher),clock_(clock){}
    DispatchStatus dispatch(SuggestionRole role,std::string_view framed,
                            const ph::CancelToken& cancel,std::string& reply) {
        ph::wipe_string(reply);
        if (role!=SuggestionRole::AuthorizedSuggestion) return DispatchStatus::Disabled;
        Request request;
        struct Wipe {Request& r;~Wipe(){ph::wipe_string(r.pinyin);}} wipe{request};
        if (!decode_request(role,framed,request)) return DispatchStatus::InvalidRequest;
        if (!gate_.allows(request,clock_.now_ms())) return DispatchStatus::Stale;
        auto result=dispatcher_.dispatch(role,framed,cancel,reply);
        if (!gate_.allows(request,clock_.now_ms())) {
            ph::wipe_string(reply); return DispatchStatus::Stale;
        }
        return result;
    }
private:
    TrustedFocusGate& gate_;
    OfflineAssociationDispatcher& dispatcher_;
    const IFocusClock& clock_;
};
} // namespace hagemi::ipc::product_association
