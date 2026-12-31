#pragma once
#include "local_agent_tools.hpp"
#include "agent_consent/agent_consent_model.hpp"
#include <mutex>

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
    explicit LocalAgentRuntime(const ac::IClock& clock):clock_(clock),consent_(clock){}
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
        return preview_locked(plan);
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
        const auto now=clock_.now_ms();
        if(!observe_clock_locked(now)){clear_context_locked();return {};}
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

    AgentPreview preview_reply(PlannerTicket ticket,const std::string& plan) {
        std::lock_guard<std::mutex> lock(mu_);
        AgentPreview out;
        if(!enabled_){out.proposal.status=ac::ConsentStatus::ExecutionDisabled;return out;}
        if(!valid_){out.proposal.status=ac::ConsentStatus::NoHostContext;return out;}
        if(!ticket||ticket.instance!=pending_.instance||ticket.sequence!=pending_.sequence){
            out.proposal.status=ac::ConsentStatus::TokenInvalid;return out;
        }
        pending_={}; // exact response is single-use even on parse failure
        auto now=clock_.now_ms();
        if(!observe_clock_locked(now)){clear_context_locked();out.proposal.status=ac::ConsentStatus::ClockRollback;return out;}
        if(now>=deadline_){out.proposal.status=ac::ConsentStatus::Expired;return out;}
        out=preview_locked(plan);
        now=clock_.now_ms();
        const bool monotonic=observe_clock_locked(now);
        if(!monotonic||now>=deadline_){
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
        return consent_.approve_proposal(shown,context_);
    }

    ac::ConsentStatus dismiss(const std::string& proposal_id) {
        std::lock_guard<std::mutex> lock(mu_);
        if(!valid_)return ac::ConsentStatus::NoHostContext;
        return consent_.revoke_or_cancel(proposal_id);
    }

    CandidateAuthorization consume(const ac::ConsentToken& token,const std::string& actual_payload) {
        std::lock_guard<std::mutex> lock(mu_);
        CandidateAuthorization result;
        if(!enabled_){result.status=ac::ConsentStatus::ExecutionDisabled;return result;}
        if(!valid_){result.status=ac::ConsentStatus::NoHostContext;return result;}
        auto auth=consent_.consume_and_authorize(token,actual_payload,context_);
        result.status=auth.status;
        if(auth.status==ac::ConsentStatus::Ok){
            result.context=context_;
            result.candidate=std::move(auth.authorized_payload);
        }
        return result;
    }

private:
    bool observe_clock_locked(std::uint64_t now) noexcept {
        if(clock_seen_&&now<last_clock_)return false;
        clock_seen_=true;last_clock_=now;return true;
    }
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
    const ac::IClock& clock_;
    ac::AgentConsentModel consent_;
    PlannerTicket pending_;
    std::uint64_t sequence_=0,deadline_=0,last_clock_=0;
    bool clock_seen_=false;
    ac::ExecutionContext context_;
    std::string selection_;
    bool enabled_=false,valid_=false;
};
} // namespace hagemi::agent_runtime
