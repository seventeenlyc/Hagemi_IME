#pragma once
#include "local_agent_runtime.hpp"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

namespace hagemi::agent_runtime {

// Offline host owner. Only explicitly injected, cooperative synthetic planner
// callbacks are supported here. They receive the explicit instruction, NOT
// the host selection, authority or approval token. They must not reenter the
// owner and must return on shutdown/cancellation in bounded time. No remote
// implementation or credentials are supplied by this module.
enum class PlannerPollStatus {
    Waiting, Delivered, Rejected, Fault, Expired, ClockRollback,
    Cancelled, Revoked, Superseded, AlreadyPolled, UnknownTicket
};
struct PlannerPollResult {
    PlannerPollStatus status=PlannerPollStatus::UnknownTicket;
    std::optional<AgentPreview> preview;
};

class AsyncLocalAgent final {
public:
    using Exchange=std::function<std::string(const std::string&,const std::atomic_bool&)>;
    static constexpr std::size_t kMaxInstructionBytes=512;
    AsyncLocalAgent(const ac::IClock& clock,Exchange exchange,
                    const std::atomic_bool* source_fault=nullptr)
        :runtime_(clock,source_fault),exchange_(std::move(exchange)),worker_([this]{run();}){}
    ~AsyncLocalAgent(){
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_=true;
            retire_locked();
            runtime_.invalidate();
        }
        cv_.notify_one();
        worker_.join(); // cooperative callback contract; never detach
    }
    AsyncLocalAgent(const AsyncLocalAgent&)=delete;
    AsyncLocalAgent& operator=(const AsyncLocalAgent&)=delete;

    void set_enabled(bool enabled){
        std::lock_guard<std::mutex> lock(mu_);
        if(!enabled)retire_locked();
        runtime_.set_enabled(enabled);
    }
    // Publish for actual context/selection changes; conservatively revokes
    // even identical repeat publications. Do not use as a heartbeat.
    ac::ConsentStatus publish_host(const ac::ExecutionContext& context,
                                   const std::string& selection){
        std::lock_guard<std::mutex> lock(mu_);
        retire_locked();runtime_.invalidate();
        return runtime_.publish_host(context,selection);
    }
    void invalidate(){
        std::lock_guard<std::mutex> lock(mu_);
        retire_locked();runtime_.invalidate();
    }
    // Every new attempt replaces queued/in-flight/ready work and previous
    // consent. The queue owns one latest pending item plus one physical
    // exchange, never waits for a callback on the host thread.
    PlannerTicket submit(const std::string& instruction,
                         std::optional<std::uint64_t> dispatch_not_after=std::nullopt){
        std::lock_guard<std::mutex> lock(mu_);
        retire_locked(PlannerPollStatus::Superseded);
        try{
            const auto ticket=runtime_.begin_plan_request();
            if(!ticket)return {};
            if(!exchange_||!ac::is_strict_utf8_text(instruction,kMaxInstructionBytes,false,true)){
                runtime_.cancel_plan_request(ticket);return {};
            }
            // The immutable grant bound applies only to admission/dispatch;
            // the existing five-second reply budget remains independent.
            if(dispatch_not_after&&runtime_.planner_request_state(ticket,dispatch_not_after)
               !=PlannerRequestState::Live)return {};
            pending_.emplace(Job{ticket,instruction,std::make_shared<std::atomic_bool>(false),dispatch_not_after});
            latest_=ticket;
            cv_.notify_one();
            return ticket;
        }catch(...){retire_locked();runtime_.invalidate();return {};}
    }
    // Status-only physical drain observation. This never samples authority,
    // consumes a reply or waits for a callback. A queued item is removed and
    // marked active (or rejected) under this same mutex, with no idle gap.
    bool worker_idle(){
        std::lock_guard<std::mutex> lock(mu_);
        return !active_&&!pending_;
    }
    // Cancellation of an older ticket must not disturb the current request.
    bool cancel(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same(ticket,latest_))return false;
        retire_locked(PlannerPollStatus::Cancelled);return true;
    }
    // A caller can retrieve only the exact latest reply, once. No preview
    // or approval is created on the worker. An expired request is cancelled
    // even if its physical callback is still blocked.
    PlannerPollResult poll_status(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same(ticket,latest_))
            return {same(ticket,terminal_ticket_)?terminal_status_:PlannerPollStatus::UnknownTicket,{}};
        const auto state=runtime_.planner_request_state(ticket);
        if(state!=PlannerRequestState::Live){
            const auto status=terminal_for(state);
            retire_locked(status);return {status,{}};
        }
        if(!ready_)return {PlannerPollStatus::Waiting,{}};
        auto reply=std::move(*ready_);
        ready_.reset();latest_={};
        terminal_ticket_=ticket;
        terminal_status_=PlannerPollStatus::Fault; // fail closed before preview
        try{
            auto value=runtime_.preview_reply(ticket,reply.plan);
            wipe(reply.plan);
            auto status=PlannerPollStatus::Rejected;
            if(value.proposal.status==ac::ConsentStatus::ClockRollback)status=PlannerPollStatus::ClockRollback;
            else if(value.proposal.status==ac::ConsentStatus::Expired)status=PlannerPollStatus::Expired;
            else if(reply.fault)status=PlannerPollStatus::Fault;
            else if(value.tool_status==ToolStatus::Ok&&value.proposal.status==ac::ConsentStatus::Ok)
                status=PlannerPollStatus::Delivered;
            terminal_status_=status==PlannerPollStatus::Delivered?PlannerPollStatus::AlreadyPolled:status;
            return {status,std::move(value)};
        }catch(...){wipe(reply.plan);runtime_.invalidate();return {PlannerPollStatus::Fault,{}};}
    }
    // Compatibility for the original offline callers. New hosts must use
    // poll_status: all statuses other than Waiting are terminal.
    std::optional<AgentPreview> poll(PlannerTicket ticket){
        return poll_status(ticket).preview;
    }
    ac::ApprovalResult approve(const ac::DisplayPlan& shown){
        std::lock_guard<std::mutex> lock(mu_);
        return runtime_.approve(shown);
    }
    ac::ConsentStatus dismiss(const std::string& proposal_id){
        std::lock_guard<std::mutex> lock(mu_);
        return runtime_.dismiss(proposal_id);
    }
    CandidateAuthorization consume(const ac::ConsentToken& token,const std::string& payload){
        std::lock_guard<std::mutex> lock(mu_);
        return runtime_.consume(token,payload);
    }
private:
    struct Job{
        PlannerTicket ticket;
        std::string instruction;
        std::shared_ptr<std::atomic_bool> cancelled;
        std::optional<std::uint64_t> dispatch_not_after;
    };
    struct Reply{std::string plan;bool fault=false;};
    static PlannerPollStatus terminal_for(PlannerRequestState state) noexcept {
        if(state==PlannerRequestState::Expired)return PlannerPollStatus::Expired;
        if(state==PlannerRequestState::ClockRollback)return PlannerPollStatus::ClockRollback;
        return PlannerPollStatus::Revoked;
    }
    static bool same(PlannerTicket a,PlannerTicket b) noexcept {
        return a&&b&&a.instance==b.instance&&a.sequence==b.sequence;
    }
    static void wipe(std::string& text) noexcept {
        volatile char* p=text.empty()?nullptr:&text[0];
        for(std::size_t i=0;i<text.size();++i)p[i]=0;
        text.clear();
    }
    void retire_locked(PlannerPollStatus status=PlannerPollStatus::Revoked){
        if(active_)active_->store(true);
        if(pending_){pending_->cancelled->store(true);wipe(pending_->instruction);pending_.reset();}
        if(ready_){wipe(ready_->plan);ready_.reset();}
        if(latest_){
            runtime_.cancel_plan_request(latest_);
            terminal_ticket_=latest_;terminal_status_=status;
        }
        latest_={};
    }
    void run(){
        std::unique_lock<std::mutex> lock(mu_);
        for(;;){
            cv_.wait(lock,[this]{return stopping_||pending_.has_value();});
            if(stopping_)return;
            Job job=std::move(*pending_);pending_.reset();
            if(!same(job.ticket,latest_)){wipe(job.instruction);continue;}
            const auto before=runtime_.planner_request_state(job.ticket,job.dispatch_not_after);
            if(before!=PlannerRequestState::Live){
                wipe(job.instruction);retire_locked(terminal_for(before));continue;
            }
            active_=job.cancelled;
            lock.unlock();
            Reply reply;
            try{reply.plan=exchange_(job.instruction,*job.cancelled);}
            catch(...){reply.plan.clear();reply.fault=true;}
            wipe(job.instruction);
            lock.lock();
            active_.reset();
            if(!stopping_&&!job.cancelled->load()&&same(job.ticket,latest_)){
                const auto after=runtime_.planner_request_state(job.ticket);
                if(after==PlannerRequestState::Live){
                    if(reply.plan.size()>kMaxPlanBytes)wipe(reply.plan);
                    ready_.emplace(std::move(reply));
                }else retire_locked(terminal_for(after));
            }else if(same(job.ticket,latest_))retire_locked();
            wipe(reply.plan);
        }
    }
    std::mutex mu_;
    std::condition_variable cv_;
    LocalAgentRuntime runtime_;
    const Exchange exchange_;
    bool stopping_=false;
    PlannerTicket latest_,terminal_ticket_;
    PlannerPollStatus terminal_status_=PlannerPollStatus::UnknownTicket;
    std::optional<Job> pending_;
    std::shared_ptr<std::atomic_bool> active_;
    std::optional<Reply> ready_;
    std::thread worker_;
};
} // namespace hagemi::agent_runtime
