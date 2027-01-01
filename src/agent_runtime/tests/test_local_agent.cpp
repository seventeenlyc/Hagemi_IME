#include "agent_host_adapter.hpp"
#include "offline_planner_channel.hpp"
#include "settings_bound_offline_agent.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>
using namespace hagemi::agent_runtime;
#define REQUIRE(e) do{if(!(e)){std::cerr<<"line "<<__LINE__<<": "<<#e<<"\n";std::exit(1);}}while(0)
struct Clock final:ac::IClock{
    std::atomic<std::uint64_t> now{1000};
    std::uint64_t now_ms()const noexcept override{return now.load();}
};
static ac::ExecutionContext context(){
    ac::ExecutionContext c;c.session_id="fixture";c.revision=1;c.scope=kInsertionScope;
    c.focus_id="fixture_focus";c.permission_epoch=1;return c;
}
static std::string calculation(std::string op,std::int64_t a,std::int64_t b){
    return nlohmann::json({{"tool","calculate"},{"op",std::move(op)},{"a",a},{"b",b}}).dump();
}
static void tools(){
    constexpr auto min=std::numeric_limits<std::int64_t>::min();
    constexpr auto max=std::numeric_limits<std::int64_t>::max();
    REQUIRE(run_local_tool(calculation("add",27,15),"").candidate=="42");
    REQUIRE(run_local_tool(calculation("subtract",27,15),"").candidate=="12");
    REQUIRE(run_local_tool(calculation("multiply",-6,-7),"").candidate=="42");
    REQUIRE(run_local_tool(calculation("divide_exact",126,3),"").candidate=="42");
    REQUIRE(run_local_tool(calculation("multiply",min,1),"").candidate==std::to_string(min));
    REQUIRE(run_local_tool(calculation("subtract",max,max),"").candidate=="0");
    REQUIRE(run_local_tool(calculation("divide_exact",min,1),"").candidate==std::to_string(min));
    REQUIRE(run_local_tool(calculation("multiply",min,0),"").candidate=="0");
    for(const auto& p:{
        calculation("add",max,1),calculation("add",min,-1),calculation("subtract",min,1),
        calculation("subtract",max,-1),calculation("multiply",min,-1),calculation("multiply",max,2),
        calculation("multiply",-max,-2),calculation("multiply",min,2),calculation("divide_exact",min,-1),
        calculation("divide_exact",1,0),calculation("divide_exact",3,2)
    })REQUIRE(run_local_tool(p,"").status==ToolStatus::ArithmeticRejected);
    for(const auto* p:{
        R"({"tool":"shell","command":"echo bad"})",
        R"({"tool":"ascii_case","mode":"upper","text":"untrusted"})",
        R"({"tool":"calculate","op":"add","a":1.5,"b":2})",
        R"({"tool":"calculate","op":"add","a":true,"b":2})",
        R"({"tool":"calculate","op":"add","a":9223372036854775808,"b":1})",
        R"({"tool":"calculate","op":"add","a":1,"a":3,"b":2})",
        R"({"tool":"count_codepoints","scope":"admin"})",
        R"({"tool":"normalize_ascii_spaces","path":"C:/data"})"
    })REQUIRE(!run_local_tool(p,"fixture").ok());
    auto nul=calculation("add",20,22);nul.push_back('\0');nul+=R"({"tool":"shell"})";
    REQUIRE(run_local_tool(nul,"fixture").status==ToolStatus::InvalidPlan);
    REQUIRE(run_local_tool(R"({"tool":"normalize_ascii_spaces"})","  你好  world  ").candidate=="你好 world");
    REQUIRE(run_local_tool(R"({"tool":"ascii_case","mode":"upper"})","你好 Abc").candidate=="你好 ABC");
    REQUIRE(run_local_tool(R"({"tool":"ascii_case","mode":"lower"})","你好 AbC").candidate=="你好 abc");
    REQUIRE(run_local_tool(R"({"tool":"count_codepoints"})","你好A").candidate=="3");
    REQUIRE(!run_local_tool(R"({"tool":"ascii_case","mode":"upper"})","bad\nline").ok());
    REQUIRE(!run_local_tool(R"({"tool":"normalize_ascii_spaces"})","   ").ok());
}
static void consent(){
    Clock clock; LocalAgentRuntime runtime(clock);auto c=context();
    const auto plan=calculation("add",20,22);
    REQUIRE(runtime.preview(plan).proposal.status==ac::ConsentStatus::ExecutionDisabled);
    runtime.set_enabled(true);
    REQUIRE(runtime.preview(plan).proposal.status==ac::ConsentStatus::NoHostContext);
    auto wrong=c;wrong.scope="external_shell";
    REQUIRE(runtime.publish_host(wrong,"")==ac::ConsentStatus::InvalidInput);
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    auto nul=plan;nul.push_back('\0');nul+="{}";
    REQUIRE(runtime.preview(nul).tool_status==ToolStatus::InvalidPlan);
    REQUIRE(runtime.preview(nul).proposal.display_plan.proposal_id.empty());
    auto preview=runtime.preview(plan);
    REQUIRE(preview.tool_status==ToolStatus::Ok && preview.proposal.status==ac::ConsentStatus::Ok);
    const auto shown=preview.proposal.display_plan;
    REQUIRE(shown.requires_consent&&shown.immutable_payload=="42"&&shown.action_kind==ac::ActionKind::ExternalMutation);
    auto forged=shown;forged.immutable_payload="43";
    REQUIRE(runtime.approve(forged).status!=ac::ConsentStatus::Ok);
    // A forged display may revoke the plan. Always use a new exact preview.
    preview=runtime.preview(plan);
    auto approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    auto wrong_payload=runtime.consume(approval.token,"wrong");
    REQUIRE(wrong_payload.status!=ac::ConsentStatus::Ok&&wrong_payload.candidate.empty());
    preview=runtime.preview(plan);
    approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    REQUIRE(runtime.consume(approval.token,"42").candidate=="42");
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());
    preview=runtime.preview(R"({"tool":"ascii_case","mode":"upper"})");
    approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    // Selection bytes changed without revision bump: the previous plan still
    // cannot be approved/replayed, even after reverting to the previous bytes.
    REQUIRE(runtime.publish_host(c,"different")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.consume(approval.token,"SYNTHETIC").candidate.empty());

    preview=runtime.preview(plan);
    approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    runtime.set_enabled(false);runtime.set_enabled(true);
    REQUIRE(runtime.publish_host(c,"")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());

    preview=runtime.preview(plan);
    REQUIRE(runtime.dismiss(preview.proposal.display_plan.proposal_id)==ac::ConsentStatus::Ok);
    REQUIRE(runtime.approve(preview.proposal.display_plan).status!=ac::ConsentStatus::Ok);
    preview=runtime.preview(plan);approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    clock.now.store(approval.token.expires_at_ms);
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());

    preview=runtime.preview(plan);approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    std::atomic<unsigned> successes{0};std::vector<std::thread> threads;
    for(int i=0;i<8;++i)threads.emplace_back([&]{
        const auto r=runtime.consume(approval.token,"42");
        if(r.status==ac::ConsentStatus::Ok){REQUIRE(r.candidate=="42"&&r.context==c);++successes;}
        else REQUIRE(r.candidate.empty());
    });
    for(auto& t:threads)t.join();
    REQUIRE(successes.load()==1);
    preview=runtime.preview(plan);approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    c.focus_id="new_focus";
    REQUIRE(runtime.publish_host(c,"")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());
}
static void planner_binding(){
    Clock clock; LocalAgentRuntime runtime(clock),other(clock);auto c=context();
    const auto plan=calculation("add",20,22);
    REQUIRE(!runtime.begin_plan_request());
    runtime.set_enabled(true);
    REQUIRE(!runtime.begin_plan_request());
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    other.set_enabled(true);REQUIRE(other.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    auto first=runtime.begin_plan_request(), foreign=other.begin_plan_request();
    REQUIRE(first&&foreign&&first.instance!=foreign.instance);
    auto second=runtime.begin_plan_request();
    REQUIRE(second&&second.sequence>first.sequence);
    REQUIRE(!runtime.cancel_plan_request(first));
    REQUIRE(runtime.preview_reply(first,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    REQUIRE(runtime.preview_reply(foreign,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    auto preview=runtime.preview_reply(second,plan);
    REQUIRE(preview.proposal.status==ac::ConsentStatus::Ok&&preview.proposal.display_plan.immutable_payload=="42");
    REQUIRE(runtime.preview_reply(second,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    auto approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    auto third=runtime.begin_plan_request();
    REQUIRE(third&&runtime.consume(approval.token,"42").candidate.empty());
    REQUIRE(runtime.cancel_plan_request(third));
    REQUIRE(runtime.preview_reply(third,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    auto pending=runtime.begin_plan_request();
    REQUIRE(runtime.publish_host(c,"changed")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    pending=runtime.begin_plan_request();
    c.revision++;
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    pending=runtime.begin_plan_request();
    runtime.set_enabled(false);runtime.set_enabled(true);
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    pending=runtime.begin_plan_request();
    REQUIRE(runtime.preview_reply(pending,"{}").tool_status==ToolStatus::InvalidPlan);
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::TokenInvalid);
    pending=runtime.begin_plan_request();
    clock.now+=LocalAgentRuntime::kPlannerReplyBudgetMs;
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::Expired);
    pending=runtime.begin_plan_request();
    --clock.now;
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::ClockRollback);
    REQUIRE(!runtime.begin_plan_request());
    ++clock.now;
    REQUIRE(runtime.publish_host(c,"synthetic")==ac::ConsentStatus::Ok);
    pending=runtime.begin_plan_request();
    std::atomic<unsigned> winners{0};std::vector<std::thread> racers;
    for(int i=0;i<8;++i)racers.emplace_back([&]{
        auto result=runtime.preview_reply(pending,plan);
        if(result.proposal.status==ac::ConsentStatus::Ok)++winners;
        else REQUIRE(result.proposal.display_plan.proposal_id.empty());
    });
    for(auto& t:racers)t.join();
    REQUIRE(winners==1);
    pending=runtime.begin_plan_request();
    preview=runtime.preview_reply(pending,plan);
    REQUIRE(preview.proposal.status==ac::ConsentStatus::Ok);
    approval=runtime.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    REQUIRE(runtime.consume(approval.token,"42").candidate=="42");
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());
    pending=runtime.begin_plan_request();runtime.invalidate();
    REQUIRE(runtime.preview_reply(pending,plan).proposal.status==ac::ConsentStatus::NoHostContext);
}
struct CrossingClock final:ac::IClock {
    mutable unsigned reads=0;
    std::uint64_t now_ms()const noexcept override {
        ++reads;
        return reads==1?1000:reads<=3?5999:6000;
    }
};
static void planner_crossing(){
    CrossingClock clock;LocalAgentRuntime runtime(clock);
    runtime.set_enabled(true);REQUIRE(runtime.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto ticket=runtime.begin_plan_request();
    REQUIRE(ticket);
    const auto result=runtime.preview_reply(ticket,calculation("add",20,22));
    REQUIRE(result.proposal.status==ac::ConsentStatus::Expired);
    REQUIRE(result.proposal.display_plan.proposal_id.empty());
    REQUIRE(runtime.preview(calculation("add",20,22)).proposal.status==ac::ConsentStatus::NoHostContext);
}
struct HiddenCrossingClock final:ac::IClock {
    mutable unsigned reads=0;
    std::uint64_t now_ms()const noexcept override {
        ++reads;
        return reads==1?1000:reads==3?6000:5999;
    }
};
static void planner_hidden_crossing(){
    HiddenCrossingClock clock;LocalAgentRuntime runtime(clock);
    runtime.set_enabled(true);REQUIRE(runtime.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto ticket=runtime.begin_plan_request();
    REQUIRE(ticket);
    auto result=runtime.preview_reply(ticket,calculation("add",20,22));
    REQUIRE(clock.reads==4);
    REQUIRE(result.proposal.status==ac::ConsentStatus::ClockRollback);
    REQUIRE(result.proposal.display_plan.proposal_id.empty());
    REQUIRE(result.proposal.display_plan.immutable_payload.empty());
    REQUIRE(runtime.approve(result.proposal.display_plan).status!=ac::ConsentStatus::Ok);
    REQUIRE(!runtime.begin_plan_request());
}
struct ApprovalRollbackClock final:ac::IClock {
    mutable unsigned reads=0;
    std::uint64_t now_ms()const noexcept override {
        ++reads;
        return reads<=3?1000:reads==4?2000:1500;
    }
};
static void planner_approval_rollback(){
    ApprovalRollbackClock clock;LocalAgentRuntime runtime(clock);
    runtime.set_enabled(true);REQUIRE(runtime.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto ticket=runtime.begin_plan_request();
    auto result=runtime.preview_reply(ticket,calculation("add",20,22));
    REQUIRE(result.proposal.status==ac::ConsentStatus::Ok&&clock.reads==4);
    auto approval=runtime.approve(result.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::ClockRollback);
    REQUIRE(approval.token.token_id.empty());
    REQUIRE(runtime.consume(approval.token,"42").candidate.empty());
}
static void async_owner(){
    Clock clock;
    std::mutex mu;std::condition_variable cv;
    std::vector<std::string> calls;
    bool release=false,release_latest=false;
    std::atomic_bool first_cancelled{false};
    auto wait_calls=[&](std::size_t n){
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return calls.size()>=n;}));
    };
    AsyncLocalAgent owner(clock,[&](const std::string& instruction,const std::atomic_bool& cancelled){
        std::unique_lock<std::mutex> lock(mu);
        calls.push_back(instruction);cv.notify_all();
        if(instruction=="blocked"){
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
            first_cancelled=cancelled.load();
        }
        if(instruction=="throws")throw std::runtime_error("synthetic failure");
        if(instruction=="oversize")return std::string(kMaxPlanBytes+1,'x');
        if(instruction=="upper"){
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release_latest;}));
            return std::string(R"({"tool":"ascii_case","mode":"upper"})");
        }
        return calculation("add",20,22);
    });
    auto await_reply=[&](PlannerTicket ticket){
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(std::chrono::steady_clock::now()<end){
            auto out=owner.poll(ticket);
            if(out)return *out;
            std::this_thread::yield();
        }
        REQUIRE(false);return AgentPreview{};
    };
    REQUIRE(!owner.submit("offline"));
    REQUIRE(owner.publish_host(context(),"fixture")==ac::ConsentStatus::ExecutionDisabled);
    owner.set_enabled(true);
    REQUIRE(!owner.submit("offline"));
    REQUIRE(owner.publish_host(context(),"fixture")==ac::ConsentStatus::Ok);
    auto first=owner.submit("blocked");REQUIRE(first);wait_calls(1);
    auto replaced=owner.submit("never-dispatched");
    auto latest=owner.submit("upper");
    REQUIRE(replaced&&latest);
    REQUIRE(!owner.cancel(first)&&!owner.cancel(replaced));
    REQUIRE(owner.poll_status(first).status==PlannerPollStatus::UnknownTicket);
    REQUIRE(owner.poll_status(replaced).status==PlannerPollStatus::Superseded);
    REQUIRE(owner.poll_status(latest).status==PlannerPollStatus::Waiting);
    auto forged=latest;forged.instance^=1;
    REQUIRE(owner.poll_status(forged).status==PlannerPollStatus::UnknownTicket);
    REQUIRE(!owner.cancel(forged));
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();wait_calls(2);
    // The stale physical reply returned, and the new exchange is blocked.
    // It must not be exposed under the latest correlation ticket.
    REQUIRE(!owner.poll(latest));
    {
        std::lock_guard<std::mutex> lock(mu);release_latest=true;
    }
    cv.notify_all();
    auto preview=await_reply(latest);
    {
        std::lock_guard<std::mutex> lock(mu);
        REQUIRE(calls.size()==2&&calls[0]=="blocked"&&calls[1]=="upper");
    }
    REQUIRE(first_cancelled&&preview.proposal.status==ac::ConsentStatus::Ok);
    REQUIRE(preview.proposal.display_plan.immutable_payload=="FIXTURE");
    auto repeated=owner.poll_status(latest);
    REQUIRE(repeated.status==PlannerPollStatus::AlreadyPolled&&!repeated.preview);
    auto approval=owner.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    REQUIRE(owner.consume(approval.token,"FIXTURE").candidate=="FIXTURE");
    REQUIRE(owner.consume(approval.token,"FIXTURE").candidate.empty());
    auto old=owner.submit("offline");REQUIRE(old);
    preview=await_reply(old);
    approval=owner.approve(preview.proposal.display_plan);
    REQUIRE(approval.status==ac::ConsentStatus::Ok);
    REQUIRE(!owner.submit(std::string(513,'x')));
    REQUIRE(owner.consume(approval.token,"42").candidate.empty());
    for(const auto* label:{"throws","oversize"}){
        auto ticket=owner.submit(label);REQUIRE(ticket);
        auto rejected=await_reply(ticket);
        REQUIRE(rejected.tool_status!=ToolStatus::Ok&&rejected.proposal.display_plan.proposal_id.empty());
    }
    // Latest ready/active reply cannot cross context or disable.
    auto pending=owner.submit("offline");REQUIRE(pending);
    REQUIRE(owner.publish_host(context(),"changed")==ac::ConsentStatus::Ok);
    REQUIRE(owner.poll_status(pending).status==PlannerPollStatus::Revoked);
    pending=owner.submit("offline");REQUIRE(pending);
    owner.set_enabled(false);
    REQUIRE(owner.poll_status(pending).status==PlannerPollStatus::Revoked&&!owner.submit("offline"));
    owner.set_enabled(true);
    REQUIRE(owner.publish_host(context(),"fixture")==ac::ConsentStatus::Ok);
    pending=owner.submit("offline");REQUIRE(pending);
    REQUIRE(owner.cancel(pending)&&!owner.cancel(pending));
    REQUIRE(owner.poll_status(pending).status==PlannerPollStatus::Cancelled);
    REQUIRE(owner.poll_status(pending).status==PlannerPollStatus::Cancelled);
    pending=owner.submit("offline");REQUIRE(pending);
    clock.now+=LocalAgentRuntime::kPlannerReplyBudgetMs;
    REQUIRE(owner.poll_status(pending).status==PlannerPollStatus::Expired&&!owner.cancel(pending));
    auto recovery=owner.submit("offline");REQUIRE(recovery);
    REQUIRE(await_reply(recovery).proposal.status==ac::ConsentStatus::Ok);
}
static void async_inflight_revocation(){
    Clock clock;
    std::mutex mu;std::condition_variable cv;
    unsigned entered=0,finished=0;
    bool release=false,saw_cancel=false;
    AsyncLocalAgent owner(clock,[&](const std::string&,const std::atomic_bool& cancelled){
        std::unique_lock<std::mutex> lock(mu);
        ++entered;cv.notify_all();
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
        saw_cancel=cancelled.load();++finished;cv.notify_all();
        return calculation("add",20,22);
    });
    owner.set_enabled(true);
    REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto active=owner.submit("block");REQUIRE(active);
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return entered==1;}));
    }
    auto queued=owner.submit("expires-while-waiting");REQUIRE(queued);
    clock.now+=LocalAgentRuntime::kPlannerReplyBudgetMs;
    REQUIRE(!owner.poll(queued)&&!owner.poll(active));
    // No new callback can start for the expired latest request.
    auto newest=owner.submit("revoked-while-waiting");REQUIRE(newest);
    owner.set_enabled(false);
    REQUIRE(!owner.poll(newest));
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return finished==1;}));
        REQUIRE(saw_cancel&&entered==1);
    }
    owner.set_enabled(true);
    REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto recovery=owner.submit("recovery");REQUIRE(recovery);
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    std::optional<AgentPreview> preview;
    while(!preview&&std::chrono::steady_clock::now()<end){
        preview=owner.poll(recovery);std::this_thread::yield();
    }
    REQUIRE(preview&&preview->proposal.status==ac::ConsentStatus::Ok);
    {
        std::lock_guard<std::mutex> lock(mu);
        REQUIRE(entered==2&&finished==2&&!saw_cancel);
    }
    REQUIRE(!owner.poll(queued)&&!owner.poll(active)&&!owner.poll(newest));
}
struct DispatchClock final:ac::IClock{
    std::atomic<std::uint64_t> now{1000};
    mutable std::atomic<unsigned> samples{0};
    std::uint64_t now_ms()const noexcept override {
        ++samples;return now.load();
    }
};
static void async_dispatch_expiry_without_poll(){
    DispatchClock clock;
    std::mutex mu;std::condition_variable cv;
    bool release=false;
    std::atomic<unsigned> calls{0};
    AsyncLocalAgent owner(clock,[&](const std::string& text,const std::atomic_bool&){
        ++calls;
        if(text=="first"){
            std::unique_lock<std::mutex> lock(mu);cv.notify_all();
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
        }
        return calculation("add",20,22);
    });
    owner.set_enabled(true);REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto first=owner.submit("first");REQUIRE(first);
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return calls.load()==1;}));
    }
    auto queued=owner.submit("expired-before-dispatch");REQUIRE(queued);
    const auto before=clock.samples.load();
    clock.now+=LocalAgentRuntime::kPlannerReplyBudgetMs;
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();
    // No host poll, cancel, publication, or new submit after clock advance.
    // The cancelled first exchange returns and the worker alone samples the
    // queued ticket at dequeue. The owner lock serializes subsequent readback.
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(clock.samples.load()==before&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
    REQUIRE(clock.samples.load()>before);
    auto out=owner.poll_status(queued);
    REQUIRE(out.status==PlannerPollStatus::Expired&&!out.preview);
    REQUIRE(calls==1);
    REQUIRE(owner.poll_status(queued).status==PlannerPollStatus::Expired);
}
static void async_poll_terminals(){
    Clock clock;
    AsyncLocalAgent owner(clock,[](const std::string& text,const std::atomic_bool&){
        if(text=="throw")throw std::runtime_error("fixture");
        if(text=="reject")return std::string("{}");
        return calculation("add",20,22);
    });
    owner.set_enabled(true);REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto await=[&](PlannerTicket ticket){
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        PlannerPollResult result;
        do{
            result=owner.poll_status(ticket);
            if(result.status!=PlannerPollStatus::Waiting)return result;
            std::this_thread::yield();
        }while(std::chrono::steady_clock::now()<end);
        REQUIRE(false);return result;
    };
    auto rejected=owner.submit("reject");REQUIRE(rejected);
    auto result=await(rejected);
    REQUIRE(result.status==PlannerPollStatus::Rejected&&result.preview&&result.preview->proposal.display_plan.proposal_id.empty());
    REQUIRE(owner.poll_status(rejected).status==PlannerPollStatus::Rejected&&!owner.poll_status(rejected).preview);
    auto faulty=owner.submit("throw");REQUIRE(faulty);
    result=await(faulty);
    REQUIRE(result.status==PlannerPollStatus::Fault&&result.preview&&result.preview->proposal.display_plan.proposal_id.empty());
    REQUIRE(owner.poll_status(faulty).status==PlannerPollStatus::Fault&&!owner.poll_status(faulty).preview);
    auto good=owner.submit("good");REQUIRE(good);
    result=await(good);
    REQUIRE(result.status==PlannerPollStatus::Delivered&&result.preview);
    auto shown=result.preview->proposal.display_plan;
    REQUIRE(shown.immutable_payload=="42");
    REQUIRE(owner.poll_status(good).status==PlannerPollStatus::AlreadyPolled&&!owner.poll_status(good).preview);
    auto token=owner.approve(shown);
    REQUIRE(token.status==ac::ConsentStatus::Ok&&owner.consume(token.token,"42").candidate=="42");
    REQUIRE(owner.consume(token.token,"42").candidate.empty());
    REQUIRE(owner.poll_status(rejected).status==PlannerPollStatus::UnknownTicket);
}
static void async_clock_rollback_terminal(){
    Clock clock;
    std::mutex mu;std::condition_variable cv;
    bool entered=false,release=false;
    AsyncLocalAgent owner(clock,[&](const std::string&,const std::atomic_bool&){
        std::unique_lock<std::mutex> lock(mu);entered=true;cv.notify_all();
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
        return calculation("add",20,22);
    });
    owner.set_enabled(true);REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
    auto ticket=owner.submit("blocked-rollback");REQUIRE(ticket);
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return entered;}));
    }
    --clock.now;
    auto out=owner.poll_status(ticket);
    REQUIRE(out.status==PlannerPollStatus::ClockRollback&&!out.preview);
    REQUIRE(owner.poll_status(ticket).status==PlannerPollStatus::ClockRollback);
    REQUIRE(!owner.submit("must-republish"));
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();
}
static void async_shutdown(){
    Clock clock;std::atomic_bool entered{false},returned{false};
    {
        AsyncLocalAgent owner(clock,[&](const std::string&,const std::atomic_bool& stop){
            entered=true;
            while(!stop.load())std::this_thread::yield();
            returned=true;return calculation("add",20,22);
        });
        owner.set_enabled(true);REQUIRE(owner.publish_host(context(),"")==ac::ConsentStatus::Ok);
        REQUIRE(owner.submit("shutdown"));
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!entered&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
        REQUIRE(entered);
    }
    REQUIRE(returned);
}

static void trusted_agent_host(){
    Clock clock;
    std::atomic<unsigned> calls{0};
    AgentHostAdapter host(clock,[&](const std::string& instruction,const std::atomic_bool&){
        REQUIRE(instruction=="command"); // no selection, context, or token crosses
        ++calls;
        return std::string(R"({"tool":"ascii_case","mode":"upper"})");
    });
    std::uint64_t seq=0;
    auto next=[&]{
        return AgentHostObservation{++seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};
    };
    auto await=[&](PlannerTicket ticket){
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        PlannerPollResult out;
        do{
            out=host.poll(ticket,next());
            if(out.status!=PlannerPollStatus::Waiting)return out;
            std::this_thread::yield();
        }while(std::chrono::steady_clock::now()<end);
        REQUIRE(false);return out;
    };
    REQUIRE(!host.submit_command(next(),"command","fixture"));
    host.set_enabled(true);
    auto bad=next();bad.focus=AgentFocusClass::Unknown;
    REQUIRE(!host.submit_command(bad,"command","fixture"));
    bad=next();bad.focus=AgentFocusClass::Denied;
    REQUIRE(!host.submit_command(bad,"command","fixture"));
    bad=next();bad.explicit_agent_permission=false;
    REQUIRE(!host.submit_command(bad,"command","fixture"));
    bad=next();bad.sampled_at_ms=0;
    REQUIRE(!host.submit_command(bad,"command","fixture"));
    bad=next();++bad.sampled_at_ms;
    REQUIRE(!host.submit_command(bad,"command","fixture"));
    REQUIRE(!host.submit_command(bad,"command","fixture")); // sequence replay
    REQUIRE(calls==0);

    auto ticket=host.submit_command(next(),"command","synthetic");
    REQUIRE(ticket);
    REQUIRE(host.confirm(next(),ticket,{}).status==ac::ConsentStatus::TokenInvalid);
    auto result=await(ticket);
    REQUIRE(result.status==PlannerPollStatus::Delivered&&result.preview);
    auto shown=result.preview->proposal.display_plan;
    REQUIRE(shown.immutable_payload=="SYNTHETIC"&&calls==1);
    PlannerTicket forged{ticket.instance,ticket.sequence+1};
    REQUIRE(host.poll(forged,next()).status==PlannerPollStatus::UnknownTicket);
    REQUIRE(host.confirm(next(),forged,shown).candidate.empty());
    REQUIRE(host.poll(ticket,next()).status==PlannerPollStatus::AlreadyPolled);
    auto accepted=host.confirm(next(),ticket,shown);
    REQUIRE(accepted.status==ac::ConsentStatus::Ok&&accepted.candidate=="SYNTHETIC"&&accepted.context==context());
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);
    shown=result.preview->proposal.display_plan;
    auto tampered=shown;tampered.immutable_payload+="x";
    REQUIRE(host.confirm(next(),ticket,tampered).status==ac::ConsentStatus::PlanDigestMismatch);
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    auto old=host.submit_command(next(),"command","old");REQUIRE(old);
    result=await(old);REQUIRE(result.preview);auto old_shown=result.preview->proposal.display_plan;
    ticket=host.submit_command(next(),"command","new");REQUIRE(ticket);
    REQUIRE(!host.cancel(old));
    REQUIRE(host.confirm(next(),old,old_shown).candidate.empty());
    result=await(ticket);REQUIRE(result.preview);
    REQUIRE(host.confirm(next(),ticket,result.preview->proposal.display_plan).candidate=="NEW");

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);shown=result.preview->proposal.display_plan;
    bad=next();bad.context.permission_epoch++;
    REQUIRE(host.confirm(bad,ticket,shown).candidate.empty());
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);shown=result.preview->proposal.display_plan;
    clock.now+=AgentHostAdapter::kObservationBudgetMs;
    // A fresh late heartbeat must not revive the expired display.
    REQUIRE(!host.observe(next()));
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);shown=result.preview->proposal.display_plan;
    const auto stale=next();
    host.invalidate(++seq);
    REQUIRE(host.confirm(stale,ticket,shown).candidate.empty());
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);shown=result.preview->proposal.display_plan;
    host.set_enabled(false);
    host.set_enabled(true);
    REQUIRE(host.confirm(next(),ticket,shown).candidate.empty());

    ticket=host.submit_command(next(),"command","synthetic");REQUIRE(ticket);
    result=await(ticket);REQUIRE(result.preview);shown=result.preview->proposal.display_plan;
    --clock.now;
    REQUIRE(host.confirm(next(),ticket,shown).status==ac::ConsentStatus::ClockRollback);
    ++clock.now;
    REQUIRE(!host.submit_command(next(),"command","synthetic"));
}
static void trusted_agent_host_expiry(){
    Clock clock;
    std::atomic_bool entered{false},cancelled{false};
    AgentHostAdapter host(clock,[&](const std::string&,const std::atomic_bool& stop){
        entered=true;
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!stop.load()&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
        cancelled=stop.load();
        return calculation("add",20,22);
    });
    host.set_enabled(true);
    auto ticket=host.submit_command({1,1000,context(),AgentFocusClass::OrdinaryUnlocked,true},"command","");
    REQUIRE(ticket);
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!entered&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
    REQUIRE(entered);
    clock.now+=AgentHostAdapter::kObservationBudgetMs;
    REQUIRE(!host.tick()); // independent from poll
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!cancelled&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    REQUIRE(cancelled);
    REQUIRE(host.poll(ticket,{2,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true}).status==PlannerPollStatus::Revoked);
}


// Fresh evidence can keep the command observable, but cannot extend the
// initial dispatch grant. This test waits for an independently sampled
// worker dequeue, with no host poll/cancel/tick after the deadline advance.
static void trusted_agent_dispatch_deadline(){
    DispatchClock clock;
    std::mutex mu;std::condition_variable cv;
    bool release=false;
    std::atomic<unsigned> calls{0};
    AgentHostAdapter host(clock,[&](const std::string& text,const std::atomic_bool&){
        ++calls;
        if(text=="blocked"){
            std::unique_lock<std::mutex> lock(mu);cv.notify_all();
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
        }
        return calculation("add",20,22);
    });
    host.set_enabled(true);
    auto sample=[&](std::uint64_t seq){
        return AgentHostObservation{seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};
    };
    auto first=host.submit_command(sample(1),"blocked","");REQUIRE(first);
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return calls.load()==1;}));
    }
    auto queued=host.submit_command(sample(2),"must-not-dispatch","");REQUIRE(queued);
    clock.now=1500;
    REQUIRE(host.observe(sample(3))); // renew observation, not dispatch grant
    const auto before=clock.samples.load();
    clock.now=2000; // exact initial grant expiry, still below 5s reply deadline
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(clock.samples.load()==before&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
    REQUIRE(clock.samples.load()>before);
    const auto out=host.poll(queued,sample(4));
    REQUIRE(out.status==PlannerPollStatus::Expired&&!out.preview);
    REQUIRE(calls==1);
}


static void dispatched_agent_keeps_reply_budget(){
    DispatchClock clock;
    std::mutex mu;std::condition_variable cv;
    bool entered=false,release=false;
    AgentHostAdapter host(clock,[&](const std::string&,const std::atomic_bool&){
        std::unique_lock<std::mutex> lock(mu);entered=true;cv.notify_all();
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
        return calculation("add",20,22);
    });
    host.set_enabled(true);
    std::uint64_t seq=0;
    auto next=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),
        AgentFocusClass::OrdinaryUnlocked,true};};
    auto ticket=host.submit_command(next(),"explicit-calculation","");REQUIRE(ticket);
    {
        std::unique_lock<std::mutex> lock(mu);
        REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return entered;}));
    }
    clock.now=1500;REQUIRE(host.observe(next()));
    clock.now=2000; // physical exchange started earlier; reply remains live
    {
        std::lock_guard<std::mutex> lock(mu);release=true;
    }
    cv.notify_all();
    PlannerPollResult out;
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    do{
        out=host.poll(ticket,next());
        if(out.status!=PlannerPollStatus::Waiting)break;
        std::this_thread::yield();
    }while(std::chrono::steady_clock::now()<end);
    REQUIRE(out.status==PlannerPollStatus::Delivered&&out.preview);
    REQUIRE(host.confirm(next(),ticket,out.preview->proposal.display_plan).candidate=="42");
}


// A host-only clock high-water sample can exceed the inner runtime's
// high-water. The shared sticky clock fault must stop the actual worker
// even when a raw rollback value is still below the initial grant deadline.
static void trusted_agent_shared_rollback(){
    DispatchClock clock;
    std::mutex mu;std::condition_variable cv;
    bool release=false;
    std::atomic<unsigned> calls{0};
    {
        AgentHostAdapter host(clock,[&](const std::string& text,const std::atomic_bool&){
            ++calls;
            if(text=="blocked"){
                std::unique_lock<std::mutex> lock(mu);cv.notify_all();
                REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
            }
            return calculation("add",20,22);
        });
        host.set_enabled(true);
        std::uint64_t seq=0;
        auto sample=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),
            AgentFocusClass::OrdinaryUnlocked,true};};
        REQUIRE(host.submit_command(sample(),"blocked",""));
        {
            std::unique_lock<std::mutex> lock(mu);
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return calls.load()==1;}));
        }
        auto queued=host.submit_command(sample(),"must-not-dispatch","");REQUIRE(queued);
        clock.now=1500;REQUIRE(host.observe(sample()));
        clock.now=2000;REQUIRE(host.tick()); // only host sees the high-water
        const auto before=clock.samples.load();
        clock.now=1900;
        {
            std::lock_guard<std::mutex> lock(mu);release=true;
        }
        cv.notify_all();
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(clock.samples.load()==before&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
        REQUIRE(clock.samples.load()>before);
        const auto out=host.poll(queued,sample());
        REQUIRE(out.status==PlannerPollStatus::ClockRollback&&!out.preview);
        clock.now=2100;
        host.set_enabled(false);host.set_enabled(true);
        REQUIRE(!host.submit_command(sample(),"still-poisoned",""));
    } // worker join makes actual callback count deterministic
    REQUIRE(calls==1);
}

namespace pc=hagemi::agent_runtime::planner_channel;
struct PlannerTransportState {
    std::vector<std::string> instructions;
    pc::Binding first{},last{};
    unsigned closes=0;
    bool wrong=false,wrong_instance=false,fail=false,malformed=false,replay=false,cancel_during=false;
    std::atomic_bool* cancel_flag=nullptr;
};
class PlannerTransportFixture final:public pc::IOfflinePlannerTransport {
public:
    explicit PlannerTransportFixture(PlannerTransportState& state):s_(state){}
    bool transact(std::string_view raw,std::string& response,const std::atomic_bool& cancel)override{
        REQUIRE(!cancel.load());
        pc::Binding b;std::string instruction;
        REQUIRE(pc::decode(pc::Direction::Request,raw,b,instruction));
        REQUIRE(!s_.last.complete()||(b.instance==s_.last.instance&&b.sequence>s_.last.sequence));
        if(!s_.first.complete())s_.first=b;
        s_.last=b;s_.instructions.push_back(instruction);
        if(s_.cancel_during){REQUIRE(s_.cancel_flag);s_.cancel_flag->store(true);}
        if(s_.fail)return false;
        if(s_.malformed){response="HAGEMI-AGENT-PLAN/1 R 01 1 00";return true;}
        if(s_.replay)b=s_.first;
        if(s_.wrong)++b.sequence;
        if(s_.wrong_instance)++b.instance;
        const std::string plan=instruction=="forbidden"?R"({"tool":"shell","command":"bad"})":
            R"({"tool":"normalize_ascii_spaces"})";
        return pc::encode(pc::Direction::Reply,b,plan,response);
    }
    void close()noexcept override{++s_.closes;}
private:
    PlannerTransportState& s_;
};
static void planner_channel_codec(){
    pc::Binding b{1,2},decoded{8,9};std::string frame,out="old";
    REQUIRE(pc::encode(pc::Direction::Request,b,"  合成  指令  ",frame));
    REQUIRE(pc::decode(pc::Direction::Request,frame,decoded,out)&&pc::same(b,decoded)&&out=="  合成  指令  ");
    REQUIRE(!pc::decode(pc::Direction::Reply,frame,decoded,out)&&!decoded.complete()&&out.empty());
    REQUIRE(pc::encode(pc::Direction::Request,b,std::string(512,'x'),frame));
    REQUIRE(!pc::encode(pc::Direction::Request,b,std::string(513,'x'),frame)&&frame.empty());
    REQUIRE(pc::encode(pc::Direction::Reply,b,std::string(1024,'x'),frame));
    REQUIRE(!pc::encode(pc::Direction::Reply,b,std::string(1025,'x'),frame)&&frame.empty());
    for(const auto* bad:{"HAGEMI-AGENT-PLAN/1 Q 0 2 61","HAGEMI-AGENT-PLAN/1 Q 01 2 61",
        "HAGEMI-AGENT-PLAN/1 Q 1 18446744073709551616 61","HAGEMI-AGENT-PLAN/1 Q 1 2 A1",
        "HAGEMI-AGENT-PLAN/1 Q 1 2 c080","HAGEMI-AGENT-PLAN/1 Q 1 2 00",
        "HAGEMI-AGENT-PLAN/1 Q 1 2 61 62","HAGEMI-AGENT-PLAN/1 Q 1  2 61",
        "HAGEMI-AGENT-PLAN/1 Q 1 2 061","HAGEMI-AGENT-PLAN/1 Q 1 2 20"})
        REQUIRE(!pc::decode(pc::Direction::Request,bad,decoded,out)&&!decoded.complete()&&out.empty());
    std::string nul="HAGEMI-AGENT-PLAN/1 Q 1 2 61";nul.push_back('\0');
    REQUIRE(!pc::decode(pc::Direction::Request,nul,decoded,out));
}
static void planner_channel_exchange(){
    std::atomic_bool cancel{false};
    {
        PlannerTransportState state;
        pc::OfflinePlannerExchange off(std::make_unique<PlannerTransportFixture>(state));
        REQUIRE(off.exchange("synthetic",cancel).empty()&&state.instructions.empty());
    }
    for(unsigned mode=0;mode<6;++mode){
        PlannerTransportState state;state.cancel_flag=&cancel;
        pc::OfflinePlannerExchange exchange(std::make_unique<PlannerTransportFixture>(state),true);
        REQUIRE(!exchange.exchange("first",cancel).empty());
        state.wrong=mode==0;state.replay=mode==1;state.malformed=mode==2;state.fail=mode==3;state.cancel_during=mode==4;state.wrong_instance=mode==5;
        REQUIRE(exchange.exchange("second",cancel).empty()&&state.closes==1);
        cancel.store(false);
        REQUIRE(exchange.exchange("third",cancel).empty()&&state.instructions.size()==2);
        exchange.close();REQUIRE(state.closes==1);
    }
    PlannerTransportState state;Clock clock;
    auto channel=std::make_shared<pc::OfflinePlannerExchange>(std::make_unique<PlannerTransportFixture>(state),true);
    AgentHostAdapter host(clock,[channel](const std::string& instruction,const std::atomic_bool& cancel){
        return channel->exchange(instruction,cancel);
    });
    host.set_enabled(true);
    std::uint64_t seq=0;
    auto sample=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};};
    const auto ticket=host.submit_command(sample(),"normalize","  合成  私有选择  ");
    REQUIRE(ticket);
    auto poll=[&](PlannerTicket t){
        PlannerPollResult result;
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        do{result=host.poll(t,sample());if(result.status!=PlannerPollStatus::Waiting)return result;
            std::this_thread::yield();}while(std::chrono::steady_clock::now()<end);
        std::abort();
    };
    auto result=poll(ticket);
    REQUIRE(result.status==PlannerPollStatus::Delivered&&result.preview);
    auto displayed=result.preview->proposal.display_plan;
    REQUIRE(displayed.immutable_payload=="合成 私有选择");
    REQUIRE(host.confirm(sample(),ticket,displayed).candidate=="合成 私有选择");
    REQUIRE(host.confirm(sample(),ticket,displayed).candidate.empty());
    auto bad=host.submit_command(sample(),"forbidden","synthetic");
    REQUIRE(bad);auto rejected=poll(bad);
    REQUIRE(rejected.status!=PlannerPollStatus::Delivered&&!rejected.preview);
    REQUIRE(state.instructions==std::vector<std::string>({"normalize","forbidden"}));
    REQUIRE(state.last.sequence==state.first.sequence+1);
}
struct AgentSettingsDirectory {
    std::filesystem::path root;
    AgentSettingsDirectory(){
        const auto temp=std::filesystem::temp_directory_path();
        for(unsigned n=0;n<64;++n){
            auto path=temp/("hagemi-agent-settings-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(n));
            if(std::filesystem::create_directory(path)){root=std::move(path);return;}
        }
        std::abort();
    }
    ~AgentSettingsDirectory(){std::error_code ec;if(!root.empty())std::filesystem::remove_all(root,ec);}
};
static void settings_bound_agent_channel(){
    AgentSettingsDirectory temp;
    hagemi::app_settings::AppSettingsStore store(temp.root,temp.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();
    cfg.ai_features_enabled=true; // explicitly offline local only, not cloud
    Clock clock;PlannerTransportState state;
    auto pipe=std::make_shared<pc::OfflinePlannerExchange>(std::make_unique<PlannerTransportFixture>(state),true);
    auto exchange=[pipe](const std::string& text,const std::atomic_bool& cancel){return pipe->exchange(text,cancel);};
    SettingsBoundOfflineAgent disabled(clock,store,exchange);
    REQUIRE(disabled.reload(10000)==AgentSettingsStatus::Disabled);
    SettingsBoundOfflineAgent host(clock,store,exchange,true);
    std::uint64_t seq=0;
    auto sample=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};};
    REQUIRE(!host.settings_current()&&!host.submit_command(sample(),"normalize","synthetic"));
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Rejected); // missing file
    REQUIRE(store.save(cfg).ok());
    REQUIRE(host.reload(10001)==AgentSettingsStatus::Rejected&&!host.settings_current());
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Applied&&host.settings_current());
    auto no_permission=sample();no_permission.explicit_agent_permission=false;
    REQUIRE(!host.submit_command(no_permission,"normalize","synthetic"));
    auto poll=[&](PlannerTicket t){
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){auto r=host.poll(t,sample());if(r.status!=PlannerPollStatus::Waiting)return r;
            REQUIRE(std::chrono::steady_clock::now()<end);std::this_thread::yield();}
    };
    auto first=host.submit_command(sample(),"normalize","  合成  选择  ");REQUIRE(first);
    auto p=poll(first);REQUIRE(p.status==PlannerPollStatus::Delivered&&p.preview);
    const auto shown=p.preview->proposal.display_plan;
    REQUIRE(shown.immutable_payload=="合成 选择");
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Applied); // identical bytes, old preview retired
    REQUIRE(host.confirm(sample(),first,shown).candidate.empty());
    auto second=host.submit_command(sample(),"normalize","  合成  新选择 ");REQUIRE(second);
    p=poll(second);REQUIRE(p.status==PlannerPollStatus::Delivered&&p.preview);
    const auto second_shown=p.preview->proposal.display_plan;
    REQUIRE(host.confirm(sample(),second,second_shown).candidate=="合成 新选择");
    REQUIRE(host.confirm(sample(),second,second_shown).candidate.empty());
    REQUIRE(state.instructions==std::vector<std::string>({"normalize","normalize"}));
    clock.now=10999;REQUIRE(host.settings_current());
    clock.now=11000;REQUIRE(!host.settings_current()&&!host.submit_command(sample(),"normalize","synthetic"));
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Applied);
    cfg.ai_features_enabled=false;REQUIRE(store.save(cfg).ok());
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Disabled&&!host.settings_current());
    REQUIRE(!host.submit_command(sample(),"normalize","synthetic"));
    cfg.ai_features_enabled=true;REQUIRE(store.save(cfg).ok()&&host.reload(10000)==AgentSettingsStatus::Applied);
    {std::ofstream out(temp.root/"settings.cfg",std::ios::binary|std::ios::trunc);out<<"bad";}
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Rejected&&!host.settings_current());
    REQUIRE(store.save(cfg).ok()&&host.reload(10000)==AgentSettingsStatus::Applied);
    clock.now=10999;REQUIRE(!host.settings_current());
    clock.now=12000;REQUIRE(host.reload(10000)==AgentSettingsStatus::ClockFault);
    REQUIRE(!host.settings_current()&&store.load().ok()&&store.load().settings==cfg);
}
struct ReadBudgetAgentClock final:ac::IClock{
    mutable unsigned reads=0;
    std::uint64_t first=1000,later=2000;
    std::uint64_t now_ms()const noexcept override{return reads++==0?first:later;}
};
static void settings_bound_agent_read_budget(){
    AgentSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();cfg.ai_features_enabled=true;
    REQUIRE(store.save(cfg).ok());
    auto exchange=[](const std::string&,const std::atomic_bool&){return calculation("add",20,22);};
    ReadBudgetAgentClock partial;
    SettingsBoundOfflineAgent host(partial,store,exchange,true);
    REQUIRE(host.reload(10000)==AgentSettingsStatus::Applied);
    partial.later=10999;REQUIRE(host.settings_current());
    partial.later=11000;REQUIRE(!host.settings_current());
    ReadBudgetAgentClock slow;slow.later=11000;
    SettingsBoundOfflineAgent expired(slow,store,exchange,true);
    REQUIRE(expired.reload(10000)==AgentSettingsStatus::Rejected&&!expired.settings_current());
    ReadBudgetAgentClock rollback;rollback.later=999;
    SettingsBoundOfflineAgent bad(rollback,store,exchange,true);
    REQUIRE(bad.reload(10000)==AgentSettingsStatus::ClockFault);
    rollback.later=2000;REQUIRE(bad.reload(10000)==AgentSettingsStatus::ClockFault);
}
static void settings_bound_agent_dispatch_expiry(bool explicit_sweep){
    AgentSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();cfg.ai_features_enabled=true;
    REQUIRE(store.save(cfg).ok());Clock clock;
    std::mutex mu;std::condition_variable cv;
    bool entered=false,release=false,finished=false;
    std::atomic<unsigned> calls{0};std::atomic_bool cancelled{false};
    const std::atomic_bool* active=nullptr;
    {
        SettingsBoundOfflineAgent host(clock,store,[&](const std::string&,const std::atomic_bool& token){
            const auto n=++calls;
            if(n==1){
                std::unique_lock<std::mutex> lock(mu);active=&token;entered=true;cv.notify_all();
                REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return release;}));
                cancelled=token.load();active=nullptr;finished=true;cv.notify_all();
            }
            return calculation("add",20,22);
        },true);
        REQUIRE(host.reload(100)==AgentSettingsStatus::Applied);
        std::uint64_t seq=0;
        auto sample=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};};
        auto first=host.submit_command(sample(),"blocked","synthetic");REQUIRE(first);
        {std::unique_lock<std::mutex> lock(mu);REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return entered;}));}
        PlannerTicket queued{};
        if(!explicit_sweep){
            // latest queued gesture has 1000ms focus freshness, but settings
            // expire at 1100 independently before the worker can dispatch it.
            queued=host.submit_command(sample(),"must-not-dispatch","synthetic");REQUIRE(queued);
        }
        clock.now=1100;
        if(explicit_sweep){
            REQUIRE(!host.tick());
            std::lock_guard<std::mutex> lock(mu);REQUIRE(active&&active->load());
        }
        {std::lock_guard<std::mutex> lock(mu);release=true;}cv.notify_all();
        {std::unique_lock<std::mutex> lock(mu);REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return finished;}));}
        if(!explicit_sweep){
            // A physical drain observation is not a host authorization
            // check. Wait for the old callback AND queued dispatch decision,
            // with no fixed scheduler delay or host poll to mask the test.
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!host.planner_idle()&&std::chrono::steady_clock::now()<end)std::this_thread::yield();
            REQUIRE(host.planner_idle()&&calls.load()==1);
            REQUIRE(!host.poll(queued,sample()).preview);
        }
        REQUIRE(!host.settings_current()&&cancelled.load());
    }
    REQUIRE(calls.load()==1);
}
// No host/authority query after advancing the clock until the blocked
// callback's own cancellation token is observed. Exercise independent
// settings expiry, shorter focus expiry, and permanent rollback refusal.
static void independent_agent_timer(bool focus_expires,bool rollback){
    AgentSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();cfg.ai_features_enabled=true;
    REQUIRE(store.save(cfg).ok());Clock clock;
    std::mutex mu;std::condition_variable cv;
    bool release=false;const std::atomic_bool* active=nullptr;
    std::atomic<unsigned> calls{0};
    SettingsBoundOfflineAgent host(clock,store,[&](const std::string&,const std::atomic_bool& token){
        if(++calls==1){
            std::unique_lock<std::mutex> lock(mu);active=&token;cv.notify_all();
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(4),[&]{return release;}));
            REQUIRE(token.load());active=nullptr;
        }
        return calculation("add",20,22);
    },true,AgentExpiryMode::IndependentBackendTimer);
    // No settings publication yet: no timer can create permission.
    std::uint64_t seq=0;
    auto sample=[&]{return AgentHostObservation{++seq,clock.now.load(),context(),AgentFocusClass::OrdinaryUnlocked,true};};
    REQUIRE(!host.submit_command(sample(),"denied","synthetic")&&calls==0);
    REQUIRE(host.reload(focus_expires?5000:100)==AgentSettingsStatus::Applied);
    const auto ticket=host.submit_command(sample(),"blocked","synthetic");REQUIRE(ticket);
    {std::unique_lock<std::mutex> lock(mu);REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return active!=nullptr;}));}
    clock.now=rollback?999:(focus_expires?2000:1100);
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    bool seen=false;
    while(std::chrono::steady_clock::now()<end){
        {std::lock_guard<std::mutex> lock(mu);seen=active&&active->load();}
        if(seen)break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(seen); // timer must cancel before exchange returns, with no tick/poll
    {std::lock_guard<std::mutex> lock(mu);release=true;}cv.notify_all();
    const auto drain_end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(!host.planner_idle()&&std::chrono::steady_clock::now()<drain_end)std::this_thread::yield();
    REQUIRE(host.planner_idle()&&calls==1);
    REQUIRE(!host.poll(ticket,sample()).preview);
    if(rollback){
        clock.now=3000;REQUIRE(host.reload(1000)==AgentSettingsStatus::ClockFault);
        REQUIRE(!host.submit_command(sample(),"denied","synthetic")&&calls==1);
    }else{
        REQUIRE(host.settings_current()==focus_expires);
        REQUIRE(host.reload(1000)==AgentSettingsStatus::Applied);
        const auto next=host.submit_command(sample(),"recover","synthetic");REQUIRE(next);
        const auto next_end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        PlannerPollResult result;
        do {result=host.poll(next,sample());if(result.preview)break;std::this_thread::yield();}
        while(std::chrono::steady_clock::now()<next_end);
        REQUIRE(result.preview&&calls==2);
    }
}
int main(){independent_agent_timer(false,false);independent_agent_timer(true,false);independent_agent_timer(false,true);settings_bound_agent_read_budget();settings_bound_agent_channel();settings_bound_agent_dispatch_expiry(false);settings_bound_agent_dispatch_expiry(true);planner_channel_codec();planner_channel_exchange();trusted_agent_shared_rollback();dispatched_agent_keeps_reply_budget();trusted_agent_dispatch_deadline();trusted_agent_host();trusted_agent_host_expiry();tools();consent();planner_binding();planner_crossing();planner_hidden_crossing();planner_approval_rollback();async_owner();async_inflight_revocation();async_dispatch_expiry_without_poll();async_poll_terminals();async_clock_rollback_terminal();async_shutdown();std::cout<<"closed local Agent tools and exact one-use candidate approval PASS\n";}
