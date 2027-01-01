#pragma once
#include "latest_association_queue.hpp"
#include "host_selection_lease.hpp"

namespace hagemi::ipc::product_association {

// Trusted host-facing offline owner. The host serializes every call with its
// composition and focus events, and holds its actual edit lock for consume.
// The gate/clock/dispatcher must outlive the queue owner. Destruction joins
// the cooperative worker off the input thread. No TSF or UI call site here.
template<class Gate,class Dispatcher,bool GateSamplesClock=false>
class AssociationHostSessionOwner final {
public:
    AssociationHostSessionOwner(Gate& gate,Dispatcher& dispatcher,
                          const IFocusClock& clock,bool isolated_fixture_enabled=false)
        :gate_(gate),clock_(clock),queue_(dispatcher,isolated_fixture_enabled),
         enabled_(isolated_fixture_enabled){}
    AssociationHostSessionOwner(const AssociationHostSessionOwner&)=delete;
    AssociationHostSessionOwner& operator=(const AssociationHostSessionOwner&)=delete;

    // The trusted caller supplies a current request using the gate's stamp.
    // Caller owns request bytes; this owner retains only the exact binding
    // and the scoped lease. No unbounded/deferred input callback.
    bool submit(const Request& r,std::uint64_t ttl_ms) {
        close();
        const auto now=clock_.now_ms();
        if(!enabled_||!ttl_ms||ttl_ms>kMaxReplyTtlMs||
           ttl_ms>std::numeric_limits<std::uint64_t>::max()-now||
           !gate_.allows(r,now)) return false;
        try {
            lease_=std::make_unique<HostSelectionLease>(r,now,now+ttl_ms);
            stamp_=r.stamp; session_=r.session_id; revision_=r.revision_id;
            sequence_=r.request_seq; id_=r.request_id; deadline_=now+ttl_ms;
            ticket_=queue_.submit(SuggestionRole::AuthorizedSuggestion,r);
            if(ticket_) return true;
        } catch (...) {}
        close();return false;
    }

    // Zero-wait polling of the actual latest reply. Raw wire frames never
    // escape this owner. A caller must clear any external display snapshot
    // whenever no valid display ticket is returned, including invalidation.
    std::optional<HostSelectionLease::DisplayTicket> poll(
        const HostSelectionAuthority& current,std::vector<std::string>& out,
        std::uint64_t* display_deadline_ms=nullptr) {
        if(display_deadline_ms)*display_deadline_ms=0;
        detail::wipe_candidates(out);
        const auto now=clock_.now_ms();
        if(!valid(current,now)) {close();return {};}
        if(selected_) return {};
        if(!received_) {
            std::string reply;
            struct Wipe {std::string& s;~Wipe(){ph::wipe_string(s);}} wipe{reply};
            const auto status=queue_.take(ticket_,reply);
            if(!status) return {};
            if(*status!=DispatchStatus::Reply||!lease_->receive(reply,current,now)){
                close();return {};
            }
            // Persist the strict decoded expiry, not just the original host
            // deadline. Consumption clears the lease, but this bound remains
            // available for the final clock/authority check.
            const auto expiry=lease_->effective_expiry_ms();
            if(expiry<=now||expiry>deadline_){close();return {};}
            deadline_=expiry;
            received_=true;
        }
        auto display=lease_->visible(current,now,out);
        if(!display||!valid(current,clock_.now_ms())) {
            detail::wipe_candidates(out);close();return {};
        }
        // Informational deadline only; the caller still must clear on
        // authority revocation and revalidate before selection/consumption.
        if(display_deadline_ms)*display_deadline_ms=deadline_;
        return display;
    }

    std::optional<HostSelectionLease::Ticket> select(
        const HostSelectionLease::DisplayTicket& display,std::size_t slot,
        bool explicit_gesture,const HostSelectionAuthority& current) {
        const auto now=clock_.now_ms();
        if(!valid(current,now)){close();return {};}
        if(!received_||selected_) return {};
        auto selected=lease_->select(display,slot,explicit_gesture,current,now);
        if(selected&&!valid(current,clock_.now_ms())) {close();return {};}
        selected_=selected.has_value();
        return selected;
    }

    // Under the real host edit lock only. This returns text for that one edit,
    // not a deferred callback or direct insertion. Always close on consumption.
    bool consume(const HostSelectionLease::Ticket& ticket,
                 const HostSelectionAuthority& current,std::string& text) {
        ph::wipe_string(text);
        const auto now=clock_.now_ms();
        const bool ok=valid(current,now)&&selected_&&lease_->consume(ticket,current,now,text)&&
            valid(current,clock_.now_ms());
        close();
        if(!ok) ph::wipe_string(text);
        return ok;
    }

    // Call synchronously on composition cancellation, focus loss, logout or
    // settings revocation. The separate gate must also invalidate its authority.
    // This does not wait for transport IO.
    void close() {
        queue_.revoke(); lease_.reset(); ticket_=0; deadline_=0;
        stamp_={}; session_=revision_=sequence_=0; id_.clear();
        received_=selected_=false;
    }

private:
    bool valid(const HostSelectionAuthority& a,std::uint64_t now) {
        if(!(lease_&&ticket_&&now<deadline_&&a.focus_and_permission&&
            same_authority(stamp_,a.stamp)&&session_==a.session&&revision_==a.revision&&
            sequence_==a.sequence&&id_==a.request_id&&
            same_authority(stamp_,gate_.current_stamp(a.session,a.revision,now)))) return false;
        // A timed gate may sample inside its own synchronization boundary.
        // Recheck the host deadline after that check, not just before it.
        if constexpr (GateSamplesClock) {
            const auto after=clock_.now_ms();
            return after>=now&&after<deadline_;
        }
        return true;
    }
    Gate& gate_;
    const IFocusClock& clock_;
    LatestAssociationQueueOwner<Dispatcher> queue_;
    const bool enabled_;
    std::unique_ptr<HostSelectionLease> lease_;
    pr::RuntimeAuthorityStamp stamp_;
    std::uint64_t session_=0,revision_=0,sequence_=0,ticket_=0,deadline_=0;
    std::string id_;
    bool received_=false,selected_=false;
};
using AssociationHostSession=AssociationHostSessionOwner<TrustedFocusGate,FocusBoundOfflineDispatcher>;
} // namespace hagemi::ipc::product_association
