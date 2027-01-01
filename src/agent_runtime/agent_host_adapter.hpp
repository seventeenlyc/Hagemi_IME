#pragma once
#include "async_local_agent.hpp"
#include <algorithm>

namespace hagemi::agent_runtime {

// In-process trusted host evidence only, not supplied by the planner or
// parsed from IPC. Unknown defaults are intentionally non-authorizing.
enum class AgentFocusClass { Unknown, OrdinaryUnlocked, Denied };
struct AgentHostObservation {
    std::uint64_t sequence=0;
    std::uint64_t sampled_at_ms=0;
    ac::ExecutionContext context;
    AgentFocusClass focus=AgentFocusClass::Unknown;
    bool explicit_agent_permission=false;
};

// Backend bridge for an explicit local Agent command and a subsequent
// confirmation gesture. Only the instruction is sent to a cooperative
// offline planner; the selection never leaves the local tool runtime.
// The trusted host serializes observations, gestures and eventual insertion;
// this adapter is not a TSF commit or an OS focus/selection collector.
class SettingsBoundOfflineAgent;
class AgentHostAdapter final {
public:
    static constexpr std::uint64_t kObservationBudgetMs=1000;
    AgentHostAdapter(const ac::IClock& clock,AsyncLocalAgent::Exchange exchange)
        :clock_(clock),agent_(clock_,std::move(exchange),&clock_.fault_flag()){}
    AgentHostAdapter(const AgentHostAdapter&)=delete;
    AgentHostAdapter& operator=(const AgentHostAdapter&)=delete;

    void set_enabled(bool enabled){
        std::lock_guard<std::mutex> lock(mu_);
        if(!enabled)retire();
        authority_deadline_=0; // legacy trusted offline fixture only
        enabled_=enabled;
        agent_.set_enabled(enabled&&!clock_fault_);
    }

    // This entry is invoked only by an explicit host command gesture. A new
    // attempt retires old selection, pending work and confirmation first.
    PlannerTicket submit_command(const AgentHostObservation& sample,
                                 const std::string& instruction,
                                 const std::string& explicit_selection){
        std::lock_guard<std::mutex> lock(mu_);
        retire();
        try {
            if(!accept_sample(sample))return {};
            if(agent_.publish_host(sample.context,explicit_selection)!=ac::ConsentStatus::Ok){
                retire();return {};
            }
            context_=sample.context;
            // Bind the original explicit gesture evidence, not a later
            // heartbeat. Overflow is refused rather than wrapping or silently
            // granting an unlimited deadline.
            if(sampled_at_>(std::numeric_limits<std::uint64_t>::max)()-kObservationBudgetMs){
                retire();return {};
            }
            auto dispatch_deadline=sampled_at_+kObservationBudgetMs;
            if(authority_deadline_)dispatch_deadline=(std::min)(dispatch_deadline,authority_deadline_);
            ticket_=agent_.submit(instruction,dispatch_deadline);
            if(!ticket_||!fresh()) {retire();return {};}
            return ticket_;
        } catch (...) {retire();return {};}
    }

    // Each poll requires fresh independent evidence. A valid but unrelated
    // ticket is not allowed to retire the current command.
    PlannerPollResult poll(PlannerTicket ticket,const AgentHostObservation& sample){
        std::lock_guard<std::mutex> lock(mu_);
        if(!check_current(sample))return {clock_fault_?PlannerPollStatus::ClockRollback:PlannerPollStatus::Revoked,{}};
        if(!same(ticket,ticket_))return {};
        try {
            auto out=agent_.poll_status(ticket);
            if(!fresh())return {clock_fault_?PlannerPollStatus::ClockRollback:PlannerPollStatus::Revoked,{}};
            if(out.status==PlannerPollStatus::Delivered&&out.preview&&
               out.preview->proposal.status==ac::ConsentStatus::Ok){
                delivered_=true;
                return out;
            }
            // No diagnostics with stale or non-authorized candidate bytes.
            if(out.status==PlannerPollStatus::ClockRollback)clock_fault_=true;
            if(out.status==PlannerPollStatus::Delivered)out.status=PlannerPollStatus::Fault;
            out.preview.reset();
            if(out.status!=PlannerPollStatus::Waiting&&out.status!=PlannerPollStatus::AlreadyPolled)retire();
            return out;
        } catch (...) {retire();return {PlannerPollStatus::Fault,{}};}
    }

    // A trusted separate confirmation gesture submits the exact full
    // displayed plan. Approval and one-use consume are serialized here;
    // no reusable token is exported and no text is committed automatically.
    CandidateAuthorization confirm(const AgentHostObservation& sample,
                                    PlannerTicket ticket,const ac::DisplayPlan& shown){
        std::lock_guard<std::mutex> lock(mu_);
        if(!check_current(sample))return {clock_fault_?ac::ConsentStatus::ClockRollback:ac::ConsentStatus::NoHostContext,{},{}};
        if(!same(ticket,ticket_)||!delivered_)return {ac::ConsentStatus::TokenInvalid,{},{}};
        try {
            const auto approval=agent_.approve(shown);
            if(approval.status!=ac::ConsentStatus::Ok){
                if(approval.status==ac::ConsentStatus::ClockRollback)clock_fault_=true;
                retire();return {approval.status,{},{}};
            }
            auto out=agent_.consume(approval.token,shown.immutable_payload);
            if(out.status==ac::ConsentStatus::ClockRollback)clock_fault_=true;
            if(!fresh())return {clock_fault_?ac::ConsentStatus::ClockRollback:ac::ConsentStatus::Expired,{},{}};
            retire();
            return out;
        } catch (...) {retire();return {ac::ConsentStatus::InvalidInput,{},{}};}
    }

    // Fresh observation without a gesture never submits/approves anything.
    bool observe(const AgentHostObservation& sample){
        std::lock_guard<std::mutex> lock(mu_);
        return check_current(sample);
    }
    // Definite focus loss/lock/revocation: ordered watermark, immediate deny.
    void invalidate(std::uint64_t sequence){
        std::lock_guard<std::mutex> lock(mu_);
        if(sequence>last_sequence_)last_sequence_=sequence;
        (void)read_now();
        if(last_now_>last_sample_time_)last_sample_time_=last_now_;
        retire();
    }
    // Status-only observation, no clock sample or authority changes.
    bool planner_idle(){return agent_.worker_idle();}
    // Host timer/event loop calls this even with no pending poll. It never
    // runs a planner or accesses live host data.
    bool tick(){
        std::lock_guard<std::mutex> lock(mu_);
        return fresh()&&static_cast<bool>(ticket_);
    }
    bool cancel(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same(ticket,ticket_))return false;
        retire();return true;
    }

private:
    friend class SettingsBoundOfflineAgent;
    // Only the owning read-only settings adapter uses this absolute gate.
    // Dispatch is clamped independently from the normal five-second reply
    // deadline; host poll/confirmation also check it before and after use.
    bool enable_until(std::uint64_t deadline){
        std::lock_guard<std::mutex> lock(mu_);
        retire();enabled_=false;authority_deadline_=0;
        agent_.set_enabled(false);
        if(!deadline||!read_now()||last_now_>=deadline)return false;
        authority_deadline_=deadline;enabled_=true;agent_.set_enabled(true);return true;
    }
    bool authorized_now() const noexcept{
        return enabled_&&(!authority_deadline_||last_now_<authority_deadline_);
    }
    static bool same(PlannerTicket a,PlannerTicket b) noexcept {
        return a&&b&&a.instance==b.instance&&a.sequence==b.sequence;
    }
    void retire(){
        ticket_={};delivered_=false;sampled_at_=0;context_={};
        agent_.invalidate();
    }
    bool read_now(){
        const auto now=clock_.now_ms();
        if(clock_fault_||clock_.fault()||(clock_seen_&&now<last_now_)){
            clock_fault_=true;retire();return false;
        }
        clock_seen_=true;last_now_=now;return true;
    }
    bool fresh(){
        if(!read_now())return false;
        if(!authorized_now()||last_now_<sampled_at_||last_now_-sampled_at_>=kObservationBudgetMs){
            retire();return false;
        }
        return true;
    }
    bool accept_sample(const AgentHostObservation& s){
        if(!read_now())return false;
        if(!s.sequence||s.sequence<=last_sequence_){retire();return false;}
        last_sequence_=s.sequence;
        if(s.sampled_at_ms<last_sample_time_||s.sampled_at_ms>last_now_||
           last_now_-s.sampled_at_ms>=kObservationBudgetMs){retire();return false;}
        last_sample_time_=s.sampled_at_ms;
        if(!authorized_now()||s.focus!=AgentFocusClass::OrdinaryUnlocked||!s.explicit_agent_permission||
           !ac::is_valid_context(s.context)||s.context.scope!=kInsertionScope||
           !s.context.revision||!s.context.permission_epoch){retire();return false;}
        sampled_at_=s.sampled_at_ms;return true;
    }
    bool check_current(const AgentHostObservation& s){
        // Expired evidence must not be revived by a late heartbeat.
        const bool was_live=fresh()&&static_cast<bool>(ticket_);
        if(!accept_sample(s)||!was_live||s.context!=context_){retire();return false;}
        return true;
    }
    // Serialize all clock reads, including worker-side runtime samples.
    // A backward sample observed inside the owner cannot be hidden by a
    // later forward host sample. This lock is never held across owner calls.
    class SharedClock final:public ac::IClock {
    public:
        explicit SharedClock(const ac::IClock& source):source_(source){}
        std::uint64_t now_ms() const noexcept override {
            std::lock_guard<std::mutex> lock(mu_);
            const auto now=source_.now_ms();
            if(seen_&&now<high_)fault_=true;
            else{seen_=true;high_=now;}
            return now;
        }
        bool fault() const noexcept {return fault_.load();}
        // Borrowed by the joined runtime; SharedClock outlives that owner.
        const std::atomic_bool& fault_flag() const noexcept {return fault_;}
    private:
        const ac::IClock& source_;
        mutable std::mutex mu_;
        mutable std::uint64_t high_=0;
        mutable bool seen_=false;
        mutable std::atomic_bool fault_{false};
    };
    std::mutex mu_;
    SharedClock clock_;
    AsyncLocalAgent agent_;
    ac::ExecutionContext context_;
    PlannerTicket ticket_;
    std::uint64_t last_sequence_=0,last_sample_time_=0,last_now_=0,sampled_at_=0,authority_deadline_=0;
    bool enabled_=false,clock_seen_=false,clock_fault_=false,delivered_=false;
};
} // namespace hagemi::agent_runtime
