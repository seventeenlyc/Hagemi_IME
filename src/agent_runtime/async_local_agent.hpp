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
class AsyncLocalAgent final {
public:
    using Exchange=std::function<std::string(const std::string&,const std::atomic_bool&)>;
    static constexpr std::size_t kMaxInstructionBytes=512;
    AsyncLocalAgent(const ac::IClock& clock,Exchange exchange)
        :runtime_(clock),exchange_(std::move(exchange)),worker_([this]{run();}){}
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
    PlannerTicket submit(const std::string& instruction){
        std::lock_guard<std::mutex> lock(mu_);
        retire_locked();
        try{
            const auto ticket=runtime_.begin_plan_request();
            if(!ticket)return {};
            if(!exchange_||!ac::is_strict_utf8_text(instruction,kMaxInstructionBytes,false,true)){
                runtime_.cancel_plan_request(ticket);return {};
            }
            pending_.emplace(Job{ticket,instruction,std::make_shared<std::atomic_bool>(false)});
            latest_=ticket;
            cv_.notify_one();
            return ticket;
        }catch(...){retire_locked();runtime_.invalidate();return {};}
    }
    // Cancellation of an older ticket must not disturb the current request.
    bool cancel(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same(ticket,latest_))return false;
        retire_locked();return true;
    }
    // A caller can retrieve only the exact latest reply, once. No preview
    // or approval is created on the worker. An expired request is cancelled
    // even if its physical callback is still blocked.
    std::optional<AgentPreview> poll(PlannerTicket ticket){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same(ticket,latest_))return {};
        if(!runtime_.planner_request_live(ticket)){retire_locked();return {};}
        if(!ready_)return {};
        std::string plan=std::move(*ready_);
        ready_.reset();latest_={};
        try{
            auto value=runtime_.preview_reply(ticket,plan);
            wipe(plan);
            return value;
        }catch(...){wipe(plan);runtime_.invalidate();return {};}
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
    };
    static bool same(PlannerTicket a,PlannerTicket b) noexcept {
        return a&&b&&a.instance==b.instance&&a.sequence==b.sequence;
    }
    static void wipe(std::string& text) noexcept {
        volatile char* p=text.empty()?nullptr:&text[0];
        for(std::size_t i=0;i<text.size();++i)p[i]=0;
        text.clear();
    }
    void retire_locked(){
        if(active_)active_->store(true);
        if(pending_){pending_->cancelled->store(true);wipe(pending_->instruction);pending_.reset();}
        if(ready_){wipe(*ready_);ready_.reset();}
        if(latest_)runtime_.cancel_plan_request(latest_);
        latest_={};
    }
    void run(){
        std::unique_lock<std::mutex> lock(mu_);
        for(;;){
            cv_.wait(lock,[this]{return stopping_||pending_.has_value();});
            if(stopping_)return;
            Job job=std::move(*pending_);pending_.reset();
            if(!same(job.ticket,latest_)||!runtime_.planner_request_live(job.ticket)){
                wipe(job.instruction);
                if(same(job.ticket,latest_))retire_locked();
                continue;
            }
            active_=job.cancelled;
            lock.unlock();
            std::string plan;
            try{plan=exchange_(job.instruction,*job.cancelled);}
            catch(...){plan.clear();}
            wipe(job.instruction);
            lock.lock();
            active_.reset();
            if(!stopping_&&!job.cancelled->load()&&same(job.ticket,latest_)&&
               runtime_.planner_request_live(job.ticket)){
                if(plan.size()>kMaxPlanBytes)wipe(plan);
                ready_.emplace(std::move(plan));
            }else if(same(job.ticket,latest_))retire_locked();
            wipe(plan);
        }
    }
    std::mutex mu_;
    std::condition_variable cv_;
    LocalAgentRuntime runtime_;
    const Exchange exchange_;
    bool stopping_=false;
    PlannerTicket latest_;
    std::optional<Job> pending_;
    std::shared_ptr<std::atomic_bool> active_;
    std::optional<std::string> ready_;
    std::thread worker_;
};
} // namespace hagemi::agent_runtime
