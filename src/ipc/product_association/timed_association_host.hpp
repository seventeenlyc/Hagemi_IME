#pragma once
#include "association_host_session.hpp"
#include "timed_focus_authority.hpp"

namespace hagemi::ai_backend { class OfflineAgentVoiceOwner; }

namespace hagemi::ipc::product_association {

// One serialized trusted host owner for the complete offline association
// path. The caller supplies only out-of-band focus samples, bounded synthetic
// composition and explicit gesture; authority, IDs and sequence originate
// here. All calls are serialized with the host's real edit lock (not
// supplied by this class). No provider I/O or sleep occurs on caller paths.
// Destroy off the input thread. Worker/clock outlive this owner.
template<class Authority=TimedFocusAuthority>
class TimedAssociationHostOwner final {
    // The timed authority is the only gate used by both the host and the
    // queue. Its own clock sample is ordered with asynchronous timer ticks;
    // the session's separate samples bound host-side candidate lifetime.
    struct GateView {
        Authority& source;
        bool allows(const Request& r,std::uint64_t) {return source.allows(r);}
        pr::RuntimeAuthorityStamp current_stamp(std::uint64_t s,std::uint64_t r,std::uint64_t) {
            return source.current_stamp(s,r);
        }
    };
public:
    TimedAssociationHostOwner(ai::ProviderWorkerSession& worker,const IFocusClock& clock,
                         bool isolated_fixture_enabled=false,
                         AssociationSettingsMode mode=AssociationSettingsMode::ExternalFixture)
        :authority_(worker,clock,isolated_fixture_enabled,mode),gate_{authority_},
         host_(gate_,authority_,clock,isolated_fixture_enabled){}
    TimedAssociationHostOwner(const TimedAssociationHostOwner&)=delete;
    TimedAssociationHostOwner& operator=(const TimedAssociationHostOwner&)=delete;
    // Use on the serialized backend owner, never an input or UI callback.
    ai::WorkerReloadStatus reload_settings(std::uint64_t ttl_ms) {
        try {reset_focus();return authority_.reload_settings(ttl_ms);}
        catch (...) {fail_closed();return ai::WorkerReloadStatus::InternalError;}
    }
    FocusDecision observe(const FocusObservation& sample) {
        try {
            const auto decision=authority_.observe(sample);
            if(decision!=FocusDecision::Authorized) {
                reset_focus();return decision;
            }
            const auto stamp=authority_.current_stamp(sample.session_id,sample.revision_id);
            if(!stamp.complete()) {reset_focus();return FocusDecision::WorkerFault;}
            if(!same_authority(stamp_,stamp)||session_!=sample.session_id||
               revision_!=sample.revision_id||focus_!=sample.focus_instance) close_request();
            stamp_=stamp;session_=sample.session_id;revision_=sample.revision_id;focus_=sample.focus_instance;
            return decision;
        } catch (...) {fail_closed();return FocusDecision::WorkerFault;}
    }
    void invalidate(std::uint64_t ordered_sequence) {
        try {authority_.invalidate(ordered_sequence);reset_focus();}
        catch (...) {fail_closed();}
    }
    // Always supersede the previous request, including invalid submissions.
    // No external request ID, stamp, sequence or permission is accepted.
    bool submit(std::string_view pinyin,std::uint64_t ttl_ms) {
        try {
            close_request();
            if(!same_authority(stamp_,authority_.current_stamp(session_,revision_))||
               sequence_==(std::numeric_limits<std::uint64_t>::max)()||
               pinyin.empty()||pinyin.size()>pw::WireLimits::kMaxPinyinLen) return false;
            Request r;
            struct Wipe { Request& r; ~Wipe(){ph::wipe_string(r.pinyin);} } wipe{r};
            r.stamp=stamp_;r.session_id=session_;r.revision_id=revision_;
            r.request_seq=++sequence_;r.request_id="host-"+std::to_string(sequence_);
            r.pinyin.assign(pinyin);
            if(!pw::is_valid_ascii_pinyin(r.pinyin))return false;
            id_=r.request_id;
            if(host_.submit(r,ttl_ms))return true;
            close_request();return false;
        } catch (...) {fail_closed();return false;}
    }
    std::optional<HostSelectionLease::DisplayTicket> poll(std::vector<std::string>& candidates,
        std::uint64_t* display_deadline_ms=nullptr) {
        if(display_deadline_ms)*display_deadline_ms=0;
        // Argument evaluation calls binding before the nested host clears
        // its output. Erase the caller's old snapshot before doing that.
        detail::wipe_candidates(candidates);
        try {return host_.poll(binding(),candidates,display_deadline_ms);}
        catch (...) {
            if(display_deadline_ms)*display_deadline_ms=0;
            detail::wipe_candidates(candidates);fail_closed();return {};
        }
    }
    std::optional<HostSelectionLease::Ticket> select(
        const HostSelectionLease::DisplayTicket& display,std::size_t slot,bool explicit_gesture) {
        try {return host_.select(display,slot,explicit_gesture,binding());}
        catch (...) {fail_closed();return {};}
    }
    // Caller must already hold its host edit lock; output may only be used
    // for that edit, and cannot be deferred or submitted as another request.
    bool consume(const HostSelectionLease::Ticket& selection,std::string& text) {
        ph::wipe_string(text);
        try {
            const bool ok=host_.consume(selection,binding(),text);
            close_request();return ok;
        } catch (...) {
            ph::wipe_string(text);fail_closed();return false;
        }
    }
    void close_request() {
        id_.clear();host_.close();
    }
private:
    friend class hagemi::ai_backend::OfflineAgentVoiceOwner;
    ai::WorkerReloadStatus publish_shared(const settings_control::Snapshot& snapshot,std::uint64_t deadline){
        try{reset_focus();return authority_.publish_shared(snapshot,deadline);}
        catch(...){fail_closed();return ai::WorkerReloadStatus::InternalError;}
    }
    bool revoke_shared(){
        // Retire both the provider grant and local queue even if either
        // cleanup reports failure. Never skip worker revocation on a queue fault.
        bool clean=false;
        try{clean=authority_.revoke_shared();}catch(...){}
        try{reset_focus();}catch(...){fail_closed();return false;}
        return clean;
    }
    void reset_focus() {
        stamp_={};focus_=session_=revision_=0;close_request();
    }
    // A failed authority query or edit boundary cannot retain an active
    // caller binding. Cancel pending work even if the authority path throws;
    // reopening requires a fresh positive focus observation.
    void fail_closed() noexcept {
        stamp_={};focus_=session_=revision_=0;id_.clear();
        try {authority_.invalidate(0);} catch (...) {}
        try {host_.close();} catch (...) {}
    }
    HostSelectionAuthority binding() {
        const auto now_stamp=authority_.current_stamp(session_,revision_);
        return {stamp_,session_,revision_,sequence_,id_,!id_.empty()&&same_authority(stamp_,now_stamp)};
    }
    // Destruction order: host joins before its gate and authority/timer.
    Authority authority_;
    GateView gate_;
    AssociationHostSessionOwner<GateView,Authority,true> host_;
    pr::RuntimeAuthorityStamp stamp_{};
    std::uint64_t focus_=0,session_=0,revision_=0,sequence_=0;
    std::string id_;
};
// Non-test callers use the fixed timed authority, never an injected gate.
using TimedAssociationHost=TimedAssociationHostOwner<TimedFocusAuthority>;
} // namespace hagemi::ipc::product_association
