#pragma once
#include "association_host_session.hpp"
#include "timed_focus_authority.hpp"

namespace hagemi::ipc::product_association {

// One serialized trusted host owner for the complete offline association
// path. The caller supplies only out-of-band focus samples, bounded synthetic
// composition and explicit gesture; authority, IDs and sequence originate
// here. All calls are serialized with the host's real edit lock (not
// supplied by this class). No provider I/O or sleep occurs on caller paths.
// Destroy off the input thread. Worker/clock outlive this owner.
class TimedAssociationHost final {
    // The timed authority is the only gate used by both the host and the
    // queue. Its own clock sample is ordered with asynchronous timer ticks;
    // the session's separate samples bound host-side candidate lifetime.
    struct GateView {
        TimedFocusAuthority& source;
        bool allows(const Request& r,std::uint64_t) {return source.allows(r);}
        pr::RuntimeAuthorityStamp current_stamp(std::uint64_t s,std::uint64_t r,std::uint64_t) {
            return source.current_stamp(s,r);
        }
    };
public:
    TimedAssociationHost(ai::ProviderWorkerSession& worker,const IFocusClock& clock,
                         bool isolated_fixture_enabled=false)
        :authority_(worker,clock,isolated_fixture_enabled),gate_{authority_},
         host_(gate_,authority_,clock,isolated_fixture_enabled){}
    TimedAssociationHost(const TimedAssociationHost&)=delete;
    TimedAssociationHost& operator=(const TimedAssociationHost&)=delete;
    FocusDecision observe(const FocusObservation& sample) {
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
    }
    void invalidate(std::uint64_t ordered_sequence) {
        authority_.invalidate(ordered_sequence);
        reset_focus();
    }
    // Always supersede the previous request, including invalid submissions.
    // No external request ID, stamp, sequence or permission is accepted.
    bool submit(std::string_view pinyin,std::uint64_t ttl_ms) {
        close_request();
        if(!same_authority(stamp_,authority_.current_stamp(session_,revision_))||
           sequence_==(std::numeric_limits<std::uint64_t>::max)()||
           pinyin.empty()||pinyin.size()>pw::WireLimits::kMaxPinyinLen) return false;
        try {
            Request r;
            struct Wipe { Request& r; ~Wipe(){ph::wipe_string(r.pinyin);} } wipe{r};
            r.stamp=stamp_;r.session_id=session_;r.revision_id=revision_;
            r.request_seq=++sequence_;r.request_id="host-"+std::to_string(sequence_);
            r.pinyin.assign(pinyin);
            if(!pw::is_valid_ascii_pinyin(r.pinyin))return false;
            id_=r.request_id;
            if(host_.submit(r,ttl_ms))return true;
        } catch (...) {}
        close_request();return false;
    }
    std::optional<HostSelectionLease::DisplayTicket> poll(std::vector<std::string>& candidates) {
        return host_.poll(binding(),candidates);
    }
    std::optional<HostSelectionLease::Ticket> select(
        const HostSelectionLease::DisplayTicket& display,std::size_t slot,bool explicit_gesture) {
        return host_.select(display,slot,explicit_gesture,binding());
    }
    // Caller must already hold its host edit lock; output may only be used
    // for that edit, and cannot be deferred or submitted as another request.
    bool consume(const HostSelectionLease::Ticket& selection,std::string& text) {
        const bool ok=host_.consume(selection,binding(),text);
        close_request();return ok;
    }
    void close_request() {
        host_.close();id_.clear();
    }
private:
    void reset_focus() {
        close_request();stamp_={};focus_=session_=revision_=0;
    }
    HostSelectionAuthority binding() {
        const auto now_stamp=authority_.current_stamp(session_,revision_);
        return {stamp_,session_,revision_,sequence_,id_,!id_.empty()&&same_authority(stamp_,now_stamp)};
    }
    // Destruction order: host joins before its gate and authority/timer.
    TimedFocusAuthority authority_;
    GateView gate_;
    AssociationHostSessionOwner<GateView,TimedFocusAuthority,true> host_;
    pr::RuntimeAuthorityStamp stamp_{};
    std::uint64_t focus_=0,session_=0,revision_=0,sequence_=0;
    std::string id_;
};
} // namespace hagemi::ipc::product_association
