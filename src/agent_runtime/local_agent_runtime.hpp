#pragma once
#include "local_agent_tools.hpp"
#include "agent_consent/agent_consent_model.hpp"
#include <atomic>
#include <mutex>
#include <optional>

namespace hagemi::agent_runtime {
// A trusted in-process IME host publishes scope, current focus/revision, and
// the explicitly authorized selection. No model-generated text can mutate
// these fields. This is not a cross-process execution credential.
inline constexpr std::string_view kInsertionScope="hagemi.ime.agent.insertion.v1";

// In-memory correlation only. The trusted planner transport retains this
// ticket out-of-band; never accept a ticket parsed from the model JSON.
struct PlannerTicket {
    std::uint64_t instance=0,sequence=0;
    explicit operator bool() const noexcept {return instance!=0&&sequence!=0;}
};
enum class PlannerRequestState { Live, Unavailable, Expired, ClockRollback };
struct AgentPreview {
    ToolStatus tool_status=ToolStatus::InvalidPlan;
    ac::ProposalResult proposal;
};
struct CandidateAuthorization {
    ac::ConsentStatus status=ac::ConsentStatus::InvalidInput;
    ac::ExecutionContext context;
    std::string candidate;
};

// Pure tools + existing consent state machine. Provides a candidate after
// exact one-use approval, never executes a tool with external side-effects,
// accesses OS data, injects text, or commits to IME. Production host must
// serialize final insertion with its authoritative context and user action.
class LocalAgentRuntime {
public:
    // Optional sticky source fault is borrowed from the trusted clock owner,
    // must outlive this runtime, and is never cleared by observations.
    explicit LocalAgentRuntime(const ac::IClock& clock,
        const std::atomic_bool* source_fault=nullptr):clock_(clock,source_fault),consent_(clock_){}
    ~LocalAgentRuntime(){try{invalidate();}catch(...){}}
    LocalAgentRuntime(const LocalAgentRuntime&)=delete;
    LocalAgentRuntime& operator=(const LocalAgentRuntime&)=delete;

    // Default OFF; disabling invalidates pending plans and selection.
    void set_enabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mu_);
        consent_.set_execution_enabled(enabled);
        if(!enabled)clear_context_locked();
        enabled_=enabled;
    }

    // Caller must be trusted and may supply only an explicit nonsensitive
    // selection. A selection-byte change revokes plans even if host revision
    // was accidentally not advanced; publication is never an implicit consent.
    ac::ConsentStatus publish_host(const ac::ExecutionContext& ctx,
                                   const std::string& explicit_selection) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!enabled_){clear_context_locked();return ac::ConsentStatus::ExecutionDisabled;}
        if(ctx.scope!=kInsertionScope ||
           (!explicit_selection.empty()&&!ac::is_strict_utf8_text(explicit_selection,kMaxSelectionBytes,false,true))){
            clear_context_locked();return ac::ConsentStatus::InvalidInput;
        }
        if(!valid_||ctx!=context_||explicit_selection!=selection_)clear_context_locked();
        const auto status=consent_.update_host_context(ctx);
        if(status!=ac::ConsentStatus::Ok){clear_context_locked();return status;}
        try{context_=ctx;selection_=explicit_selection;valid_=true;}
        catch(...){clear_context_locked();return ac::ConsentStatus::InvalidInput;}
        return ac::ConsentStatus::Ok;
    }

    void invalidate() {
        std::lock_guard<std::mutex> lock(mu_);
        clear_context_locked();
    }

    // Synchronous local plan only. Asynchronous planner responses must use
    // preview_reply with a trusted transport ticket. A preview
    // carries the exact output bytes and fixed action summary for the host
    // confirmation. No automatic insertion or arbitrary mutation can occur.
    AgentPreview preview(const std::string& plan) {
        std::lock_guard<std::mutex> lock(mu_);
        pending_={};
        clock_.begin_observation();
        auto out=preview_locked(plan);
        if(clock_.rolled_back()){clear_context_locked();out={};out.proposal.status=ac::ConsentStatus::ClockRollback;}
        return out;
    }

    // Admit only one latest outstanding asynchronous planner request. A new
    // request revokes any previous preview/token, including when the request
    // cannot be admitted. No model call is performed here.
    static constexpr std::uint64_t kPlannerReplyBudgetMs=5000;
    PlannerTicket begin_plan_request() {
        std::lock_guard<std::mutex> lock(mu_);
        pending_={};
        consent_.invalidate_all();
        if(!enabled_||!valid_||consent_.instance_id()==0||
           sequence_==(std::numeric_limits<std::uint64_t>::max)())return {};
        if(consent_.update_host_context(context_)!=ac::ConsentStatus::Ok)return {};
        clock_.begin_observation();
        const auto now=clock_.now_ms();
        if(clock_.rolled_back()){clear_context_locked();return {};}
        if(now>(std::numeric_limits<std::uint64_t>::max)()-kPlannerReplyBudgetMs)return {};
        deadline_=now+kPlannerReplyBudgetMs;
        pending_={consent_.instance_id(),++sequence_};
        return pending_;
    }

    // Cancel only the exact pending transport request. A delayed cancellation
    // for an older request must not cancel the newer one.
    bool cancel_plan_request(PlannerTicket ticket) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!ticket||ticket.instance!=pending_.instance||ticket.sequence!=pending_.sequence)return false;
        pending_={};
        return true;
    }

    // Exact pending check for a joined planner owner before dispatch or poll.
    // Never extends the request deadline or authorizes a display.
    PlannerRequestState planner_request_state(PlannerTicket ticket,
        std::optional<std::uint64_t> dispatch_not_after=std::nullopt) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!enabled_||!valid_||!ticket||ticket.instance!=pending_.instance||
           ticket.sequence!=pending_.sequence)return PlannerRequestState::Unavailable;
        const auto now=clock_.now_ms();
        if(clock_.rolled_back()){clear_context_locked();return PlannerRequestState::ClockRollback;}
        if(now>=deadline_||(dispatch_not_after&&now>=*dispatch_not_after)){
            pending_={};return PlannerRequestState::Expired;
        }
        return PlannerRequestState::Live;
    }
    bool planner_request_live(PlannerTicket ticket) {
        return planner_request_state(ticket)==PlannerRequestState::Live;
    }

    AgentPreview preview_reply(PlannerTicket ticket,const std::string& plan) {
        std::lock_guard<std::mutex> lock(mu_);
        AgentPreview out;
        if(!enabled_){out.proposal.status=ac::ConsentStatus::ExecutionDisabled;return out;}
        if(!valid_){out.proposal.status=ac::ConsentStatus::NoHostContext;return out;}
        if(!ticket||ticket.instance!=pending_.instance||ticket.sequence!=pending_.sequence){
            out.proposal.status=ac::ConsentStatus::TokenInvalid;return out;
        }
        pending_={}; // exact response is single-use even on parse failure
        const auto now=clock_.now_ms();
        if(clock_.rolled_back()){clear_context_locked();out.proposal.status=ac::ConsentStatus::ClockRollback;return out;}
        if(now>=deadline_){out.proposal.status=ac::ConsentStatus::Expired;return out;}
        out=preview_locked(plan);
        (void)clock_.now_ms();
        const bool monotonic=!clock_.rolled_back();
        if(!monotonic||clock_.high_water()>=deadline_){
            // A proposal might have been created while the deadline crossed.
            // Revoke before returning; never expose that candidate.
            clear_context_locked();
            out={};out.proposal.status=monotonic?ac::ConsentStatus::Expired:ac::ConsentStatus::ClockRollback;
        }
        return out;
    }

private:
    AgentPreview preview_locked(const std::string& plan) {
        AgentPreview out;
        if(!enabled_){out.proposal.status=ac::ConsentStatus::ExecutionDisabled;return out;}
        if(!valid_){out.proposal.status=ac::ConsentStatus::NoHostContext;return out;}
        const auto value=run_local_tool(plan,selection_);
        out.tool_status=value.status;
        if(!value.ok())return out;
        ac::ActionProposalInput input;
        input.action_kind=ac::ActionKind::ExternalMutation; // intended candidate insertion only
        input.context=context_;
        input.summary=value.summary;
        input.immutable_payload=value.candidate;
        out.proposal=consent_.submit_proposal(input);
        return out;
    }

public:
    // Separate trusted human gesture; model output never enters this method.
    ac::ApprovalResult approve(const ac::DisplayPlan& shown) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!enabled_)return {ac::ConsentStatus::ExecutionDisabled,{}};
        if(!valid_)return {ac::ConsentStatus::NoHostContext,{}};
        clock_.begin_observation();
        auto out=consent_.approve_proposal(shown,context_);
        if(clock_.rolled_back()){clear_context_locked();return {ac::ConsentStatus::ClockRollback,{}};}
        return out;
    }

    ac::ConsentStatus dismiss(const std::string& proposal_id) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!valid_)return ac::ConsentStatus::NoHostContext;
        clock_.begin_observation();
        const auto status=consent_.revoke_or_cancel(proposal_id);
        if(clock_.rolled_back()){clear_context_locked();return ac::ConsentStatus::ClockRollback;}
        return status;
    }

    CandidateAuthorization consume(const ac::ConsentToken& token,const std::string& actual_payload) {
        std::lock_guard<std::mutex> lock(mu_);
        CandidateAuthorization result;
        if(!enabled_){result.status=ac::ConsentStatus::ExecutionDisabled;return result;}
        if(!valid_){result.status=ac::ConsentStatus::NoHostContext;return result;}
        clock_.begin_observation();
        auto auth=consent_.consume_and_authorize(token,actual_payload,context_);
        if(clock_.rolled_back()){clear_context_locked();result.status=ac::ConsentStatus::ClockRollback;return result;}
        result.status=auth.status;
        if(auth.status==ac::ConsentStatus::Ok){
            result.context=context_;
            result.candidate=std::move(auth.authorized_payload);
        }
        return result;
    }

private:
    // Both the planner and the inner consent model sample this adapter under
    // mu_. Its high-water mark includes consent's internal samples; a reply
    // cannot hide a deadline crossing or rollback between outer samples.
    class CheckedClock final:public ac::IClock {
    public:
        explicit CheckedClock(const ac::IClock& source,const std::atomic_bool* source_fault)
            :source_(source),source_fault_(source_fault){}
        std::uint64_t now_ms() const noexcept override {
            const auto now=source_.now_ms();
            if(seen_&&now<high_water_)rollback_=true;
            else {seen_=true;high_water_=now;}
            return now;
        }
        void begin_observation() noexcept {rollback_=false;}
        bool rolled_back() const noexcept {return rollback_||(source_fault_&&source_fault_->load());}
        std::uint64_t high_water() const noexcept {return high_water_;}
    private:
        const ac::IClock& source_;
        const std::atomic_bool* source_fault_;
        mutable std::uint64_t high_water_=0;
        mutable bool seen_=false,rollback_=false;
    };
    void clear_context_locked() {
        pending_={};deadline_=0;
        consent_.invalidate_all();
        // Selection can contain user text in a future integration. Best-effort
        // overwrite only; no secure-erasure claim for model or allocator copies.
        volatile char* p=selection_.empty()?nullptr:&selection_[0];
        for(std::size_t i=0;i<selection_.size();++i)p[i]=0;
        selection_.clear();
        context_={};valid_=false;
    }
    std::mutex mu_;
    CheckedClock clock_;
    ac::AgentConsentModel consent_;
    PlannerTicket pending_;
    std::uint64_t sequence_=0,deadline_=0;
    ac::ExecutionContext context_;
    std::string selection_;
    bool enabled_=false,valid_=false;
};
} // namespace hagemi::agent_runtime
