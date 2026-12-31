#include "local_agent_runtime.hpp"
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
int main(){tools();consent();std::cout<<"closed local Agent tools and exact one-use candidate approval PASS\n";}
