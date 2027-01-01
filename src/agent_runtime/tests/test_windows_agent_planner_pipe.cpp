#include "agent_host_adapter.hpp"
#include "windows_offline_planner_transport.hpp"
#include <chrono>
#include <cwchar>
#include <cerrno>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace ar=hagemi::agent_runtime;
namespace pc=ar::planner_channel;
namespace ac=hagemi::agent_consent;
namespace wc=hagemi::ipc::worker_channel;
#define REQUIRE(e) do{if(!(e))throw std::runtime_error("native Agent fixture line "+std::to_string(__LINE__));}while(0)

namespace {
class Clock final:public ac::IClock{
public:
    std::uint64_t now_ms()const noexcept override{return 1000;}
};
struct Child {
    wc::Handle process;
    ~Child(){if(process&&WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT){
        // Only the exact child privately launched for this test.
        (void)TerminateProcess(process.get(),250);
        (void)WaitForSingleObject(process.get(),5000);
    }}
};
wc::Handle launch(const std::wstring& name){
    std::vector<wchar_t> path(32768);
    const DWORD size=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    REQUIRE(size&&size<path.size());
    const std::wstring exe(path.data(),size);
    std::wstring command=L"\""+exe+L"\" --synthetic-planner \""+name+L"\" "+std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    REQUIRE(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,
        CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process));
    wc::Handle thread(process.hThread);
    return wc::Handle(process.hProcess);
}
int child_main(const std::wstring& name,DWORD parent_pid){
    // The launcher passes the exact live parent; authentication occurs before
    // any bytes. This fixture never establishes a production Worker role.
    wc::Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,parent_pid));
    REQUIRE(parent);
    auto channel=wc::connect_peer(name,parent.get());
    REQUIRE(channel);
    pc::Binding first{};
    for(unsigned i=0;i<2;++i){
        std::string raw,instruction,reply;
        REQUIRE(channel.read(raw,5000));
        pc::Binding request{};
        REQUIRE(pc::decode(pc::Direction::Request,raw,request,instruction));
        if(i==0){REQUIRE(instruction=="normalize");first=request;}
        else{
            REQUIRE(instruction=="mismatch"&&request.instance==first.instance&&request.sequence==first.sequence+1);
            ++request.sequence; // explicit negative control: wrong transport correlation
        }
        // The child has no host selection/context/consent and only returns
        // a fixed synthetic plan, never a candidate or command execution.
        REQUIRE(pc::encode(pc::Direction::Reply,request,R"({"tool":"normalize_ascii_spaces"})",reply));
        REQUIRE(channel.write(reply,1500));
    }
    // Remain live until authenticated parent closes the failed channel.
    std::string unexpected;
    wc::ReadStatus status{};
    REQUIRE(!channel.read(unexpected,5000,&status));
    REQUIRE(status==wc::ReadStatus::IoFailed||status==wc::ReadStatus::PeerRejected);
    return 0;
}
void parent_main(){
    const auto name=wc::new_address();REQUIRE(!name.empty());
    auto server=wc::create_server(name);REQUIRE(server);
    Child child{launch(name)};
    wc::AcceptStatus status{};
    auto pipe=wc::accept_peer(server,child.process.get(),5000,status);
    REQUIRE(pipe&&status==wc::AcceptStatus::Authenticated);
    auto transport=std::make_unique<pc::WindowsOfflinePlannerTransport>(std::move(pipe));
    auto exchange=std::make_shared<pc::OfflinePlannerExchange>(std::move(transport),true);
    Clock clock;
    {
        ar::AgentHostAdapter host(clock,[exchange](const std::string& text,const std::atomic_bool& cancelled){
            return exchange->exchange(text,cancelled);
        });
        ac::ExecutionContext context;
        context.session_id="fixture";context.revision=1;context.scope=ar::kInsertionScope;
        context.focus_id="fixture_focus";context.permission_epoch=1;
        unsigned seq=0;
        auto sample=[&]{return ar::AgentHostObservation{++seq,clock.now_ms(),context,
            ar::AgentFocusClass::OrdinaryUnlocked,true};};
        REQUIRE(!host.submit_command(sample(),"normalize","synthetic"));
        host.set_enabled(true);
        auto poll=[&](ar::PlannerTicket ticket){
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(4);
            for(;;){
                auto result=host.poll(ticket,sample());
                if(result.status!=ar::PlannerPollStatus::Waiting)return result;
                REQUIRE(std::chrono::steady_clock::now()<end);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        };
        const auto first=host.submit_command(sample(),"normalize","  合成  私有选择  ");
        REQUIRE(first);
        const auto preview=poll(first);
        REQUIRE(preview.status==ar::PlannerPollStatus::Delivered&&preview.preview);
        const auto shown=preview.preview->proposal.display_plan;
        REQUIRE(shown.immutable_payload=="合成 私有选择");
        REQUIRE(host.confirm(sample(),first,shown).candidate=="合成 私有选择");
        REQUIRE(host.confirm(sample(),first,shown).candidate.empty());
        const auto mismatch=host.submit_command(sample(),"mismatch","synthetic");
        REQUIRE(mismatch);
        const auto refused=poll(mismatch);
        REQUIRE(refused.status!=ar::PlannerPollStatus::Delivered&&!refused.preview);
        const auto closed=host.submit_command(sample(),"closed","synthetic");
        REQUIRE(closed);
        const auto closed_reply=poll(closed);
        REQUIRE(closed_reply.status!=ar::PlannerPollStatus::Delivered&&!closed_reply.preview);
    } // joined planner owner before channel closure
    exchange->close();
    REQUIRE(WaitForSingleObject(child.process.get(),5000)==WAIT_OBJECT_0);
    DWORD code=1;REQUIRE(GetExitCodeProcess(child.process.get(),&code)&&code==0);
}
} // namespace

int wmain(int argc,wchar_t** argv){
    try{
        if(argc==4&&std::wstring(argv[1])==L"--synthetic-planner"){
            wchar_t* end=nullptr;errno=0;const auto pid=std::wcstoul(argv[3],&end,10);
            REQUIRE(!errno&&end&&!*end&&pid>0&&pid<=MAXDWORD);
            return child_main(argv[2],static_cast<DWORD>(pid));
        }
        REQUIRE(argc==1);
        parent_main();
        std::cout<<"authenticated Windows offline Agent planner pipe PASS\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
