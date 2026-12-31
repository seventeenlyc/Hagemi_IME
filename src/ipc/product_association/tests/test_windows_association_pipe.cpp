#include "ipc/worker_channel/windows_worker_channel.hpp"
#include "timed_focus_authority.hpp"
#include "host_selection_lease.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <iostream>
#include <stdexcept>
#include <cwchar>
#include <cerrno>
#include <vector>
#include <atomic>
#include <chrono>
#include <thread>

namespace pa = hagemi::ipc::product_association;
namespace wc = hagemi::ipc::worker_channel;
namespace fixture = hagemi::ai::fixture;
namespace as = hagemi::app_settings;
namespace cs = hagemi::config_store;
using namespace pa;
#define REQUIRE(e) do { if (!(e)) throw std::runtime_error("native association test line " + std::to_string(__LINE__)); } while (false)

namespace {
class TestClock final : public IFocusClock {
public:
    std::uint64_t now_ms() const noexcept override { return tick.load(); }
    std::atomic<std::uint64_t> tick{1000};
};
struct TempSettings {
    std::filesystem::path root;
    explicit TempSettings(const std::wstring& name) {
        REQUIRE(name.size() >= 32);
        auto candidate = std::filesystem::temp_directory_path() /
            (L"HagemiAssociationPipeTest-" + name.substr(name.size()-32));
        REQUIRE(std::filesystem::create_directory(candidate));
        root = std::move(candidate);
    }
    ~TempSettings() {
        std::error_code ec;
        std::filesystem::remove(root/"settings.cfg",ec);
        std::filesystem::remove(root,ec);
    }
};
struct Child {
    wc::Handle process;
    ~Child() {
        if (process && WaitForSingleObject(process.get(),0)==WAIT_TIMEOUT) {
            // Only the exact process privately created for this test.
            (void)TerminateProcess(process.get(),250);
            (void)WaitForSingleObject(process.get(),5000);
        }
    }
};
wc::Handle launch(const std::wstring& name) {
    std::vector<wchar_t> path(32768);
    const DWORD size=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    REQUIRE(size && size<path.size());
    const std::wstring exe(path.data(),size);
    std::wstring command=L"\""+exe+L"\" --synthetic-child \""+name+L"\" "+
        std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION info{};
    REQUIRE(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,
        CREATE_NO_WINDOW,nullptr,nullptr,&startup,&info));
    wc::Handle thread(info.hThread);
    return wc::Handle(info.hProcess);
}
std::string stamp_record(const pr::RuntimeAuthorityStamp& stamp) {
    if (!stamp.complete()) return "OFF";
    return "STAMP "+std::to_string(stamp.instance_id)+" "+
        std::to_string(stamp.config_generation)+" "+std::to_string(stamp.context_generation);
}
pr::RuntimeAuthorityStamp parse_stamp(std::string_view line) {
    std::array<std::string_view,4> parts{};
    std::size_t n=0;
    pr::RuntimeAuthorityStamp result{};
    REQUIRE(detail::tokens(line,parts,n)&&n==4&&parts[0]=="STAMP"&&
        detail::number(parts[1],result.instance_id)&&
        detail::number(parts[2],result.config_generation)&&
        detail::number(parts[3],result.context_generation)&&result.complete());
    return result;
}
int child_main(const std::wstring& name,DWORD parent_pid) {
    // Neither the pipe name nor a claimed PID alone grants a role.
    // The private test launcher uses the exact live parent process for the
    // same-SID/session channel check; no production role is established.
    wc::Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,parent_pid));
    REQUIRE(parent);
    auto ch=wc::connect_peer(name,parent.get());
    REQUIRE(ch);
    TempSettings temp(name);
    as::AppSettingsStore settings(temp.root,temp.root/"settings.cfg");
    auto creds=std::make_shared<cs::InMemoryConfigStore>();
    cs::SecretBuffer secret;
    REQUIRE(cs::SecretBuffer::try_from_string(fixture::kGeminiFixtureKey,secret));
    REQUIRE(creds->write({"gemini","api_key"},secret).status==cs::StoreStatus::Ok);
    secret.clear();
    unsigned calls=0;
    auto wire=std::make_shared<fixture::RealWire>();
    auto transport=std::make_shared<fixture::FixtureTransport>(&calls);
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=1000;
    ai::ProviderWorkerSession worker(settings,creds,wire,transport,limits);
    REQUIRE(!worker.current_view().enabled);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    TestClock clock;
    TimedFocusAuthority gate(worker,clock,true);
    FocusObservation obs{0,0,0,4,5,DesktopState::NormalUnlocked,
        FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    bool positive=false;
    // These exact commands exist ONLY in the test executable. Test observations
    // are generated here, never parsed from the association request fields.
    for (unsigned i=0;i<40;++i) {
        std::string message,reply;
        REQUIRE(ch.read(message,5000));
        if (message=="TEST_STOP") return 0;
        ++clock.tick;
        if (message=="TEST_STAMP") {
            reply=stamp_record(gate.current_stamp(4,5));
        } else if (message=="TEST_CALLS") {
            reply=std::to_string(calls);
        } else if (message=="TEST_POSITIVE") {
            REQUIRE(!positive);
            ++obs.sequence;++obs.focus_instance;obs.sampled_at_ms=clock.now_ms();
            REQUIRE(gate.observe(obs)==FocusDecision::Authorized);
            positive=true;
            reply=stamp_record(gate.current_stamp(4,5));
        } else if (message=="TEST_REVOKE") {
            REQUIRE(positive);
            gate.invalidate(++obs.sequence);
            positive=false;
            reply=stamp_record(gate.current_stamp(4,5));
        } else if (message=="TEST_EXPIRE") {
            REQUIRE(positive&&worker.current_view().stamp.complete());
            clock.tick.fetch_add(kFocusFreshnessMs);
            // Observe the actual Worker authority without invoking any gate
            // API. Only the independent timer can revoke this idle lease.
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(worker.current_view().stamp.complete() &&
                  std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            REQUIRE(!worker.current_view().stamp.complete());
            positive=false;
            reply=stamp_record(worker.current_view().stamp);
        } else {
            ph::CancelToken cancel;
            const auto status=gate.dispatch(SuggestionRole::AuthorizedSuggestion,message,cancel,reply);
            if (status!=DispatchStatus::Reply) {
                REQUIRE(reply.empty());
                reply="REJECT";
            }
        }
        REQUIRE(ch.write(reply,3000));
    }
    return 24;
}
void parent_main() {
    const auto name=wc::new_address();
    REQUIRE(!name.empty());
    auto server=wc::create_server(name);
    REQUIRE(server);
    Child child{launch(name)};
    wc::AcceptStatus status{};
    auto channel=wc::accept_peer(server,child.process.get(),5000,status);
    REQUIRE(channel&&status==wc::AcceptStatus::Authenticated);
    auto call=[&](std::string_view message) {
        std::string reply;
        REQUIRE(channel.write(message,3000));
        REQUIRE(channel.read(reply,3000));
        return reply;
    };
    auto frame=[](const Request& r) {
        std::string message;
        REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,r,message));
        return message;
    };
    REQUIRE(call("TEST_STAMP")=="OFF");
    const Request forged{{1,1,1},4,5,1,"synthetic-denied","ai"};
    REQUIRE(call(frame(forged))=="REJECT"&&call("TEST_CALLS")=="0");
    const auto authority=parse_stamp(call("TEST_POSITIVE"));
    REQUIRE(call("HAGEMI-ASSOC/1 S bogus")=="REJECT"&&call("TEST_CALLS")=="0");
    const Request first{authority,4,5,1,"synthetic-first","ai"};
    auto old=call(frame(first));
    ReplyGate control(first,1000,1500);
    Reply candidates;
    REQUIRE(control.receive(old,authority,4,5,1,first.request_id,1001,candidates));
    REQUIRE(candidates.candidates==std::vector<std::string>({"AI 助手","AI 输入法"}));
    REQUIRE(!candidates.direct_commit_allowed);
    const Request second{authority,4,5,2,"synthetic-second","ai"};
    const auto newest=call(frame(second));
    ReplyGate stale(first,1000,1500),latest(second,1000,1500);
    REQUIRE(!stale.receive(old,authority,4,5,2,second.request_id,1001,candidates)&&candidates.candidates.empty());
    REQUIRE(latest.receive(newest,authority,4,5,2,second.request_id,1001,candidates));
    REQUIRE(!latest.receive(newest,authority,4,5,2,second.request_id,1001,candidates)&&candidates.candidates.empty());
    REQUIRE(call("TEST_CALLS")=="2");
    REQUIRE(call("TEST_REVOKE")=="OFF");
    REQUIRE(call(frame(second))=="REJECT"&&call("TEST_CALLS")=="2");
    const auto renewed=parse_stamp(call("TEST_POSITIVE"));
    REQUIRE(!same_authority(renewed,authority));
    ReplyGate prior(second,1000,1500);
    REQUIRE(!prior.receive(newest,renewed,4,5,2,second.request_id,1001,candidates)&&candidates.candidates.empty());
    REQUIRE(call(frame(second))=="REJECT"&&call("TEST_CALLS")=="2");
    const Request third{renewed,4,5,3,"synthetic-third","ai"};
    const auto fresh=call(frame(third));
    ReplyGate new_gate(third,1000,1500);
    REQUIRE(new_gate.receive(fresh,renewed,4,5,3,third.request_id,1001,candidates));
    REQUIRE(call("TEST_CALLS")=="3");
    // True native-pipe reply -> host display -> explicit selection ticket.
    // No edit is invoked; the synthetic host owner samples the exact child
    // stamp again at the simulated edit boundary.
    HostSelectionAuthority host{renewed,4,5,3,third.request_id,true};
    HostSelectionLease lease(third,1000,1500);
    REQUIRE(lease.receive(fresh,host,1001));
    std::vector<std::string> visible;
    auto display=lease.visible(host,1002,visible);
    REQUIRE(display&&visible==std::vector<std::string>({"AI 助手","AI 输入法"}));
    REQUIRE(!lease.select(*display,1,false,host,1002));
    auto ticket=lease.select(*display,1,true,host,1002);
    REQUIRE(ticket);
    // Let the independent child timer expire while no dispatch is running.
    REQUIRE(call("TEST_EXPIRE")=="OFF");
    detail::wipe_candidates(visible);
    candidates.clear();
    REQUIRE(call(frame(third))=="REJECT"&&call("TEST_CALLS")=="3");
    HostSelectionAuthority expired=host;expired.stamp={};expired.focus_and_permission=false;
    std::string synthetic_edit;
    REQUIRE(!lease.consume(*ticket,expired,1003,synthetic_edit)&&synthetic_edit.empty());

    const auto recovered=parse_stamp(call("TEST_POSITIVE"));
    REQUIRE(!same_authority(recovered,renewed));
    const Request fourth{recovered,4,5,4,"synthetic-fourth","ai"};
    const auto frame4=call(frame(fourth));
    HostSelectionAuthority latest_host{recovered,4,5,4,fourth.request_id,true};
    HostSelectionLease current(fourth,1004,1500);
    REQUIRE(current.receive(frame4,latest_host,1005));
    auto d4=current.visible(latest_host,1006,visible);
    REQUIRE(d4&&visible.size()==2);
    REQUIRE(!current.select(*display,1,true,latest_host,1006)); // old display event
    auto t4=current.select(*d4,1,true,latest_host,1006); REQUIRE(t4);
    latest_host.stamp=parse_stamp(call("TEST_STAMP"));
    REQUIRE(current.consume(*t4,latest_host,1007,synthetic_edit)&&synthetic_edit=="AI 输入法");
    detail::wipe_candidates(visible);
    REQUIRE(!current.consume(*t4,latest_host,1008,synthetic_edit)&&synthetic_edit.empty());
    REQUIRE(call("TEST_CALLS")=="4");
    REQUIRE(channel.write("TEST_STOP",3000));
    REQUIRE(WaitForSingleObject(child.process.get(),5000)==WAIT_OBJECT_0);
    DWORD exit_code=255;
    REQUIRE(GetExitCodeProcess(child.process.get(),&exit_code)&&exit_code==0);
    std::cout<<"actual authenticated Windows cross-process association, focus and Worker fixture PASS\n";
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if (argc==4&&std::wstring_view(argv[1])==L"--synthetic-child") {
            std::wstring_view digits(argv[3]);
            REQUIRE(!digits.empty()&&digits.size()<=10);
            for (const auto ch:digits) REQUIRE(ch>=L'0'&&ch<=L'9');
            wchar_t* end=nullptr;
            errno=0;
            const auto pid=std::wcstoul(argv[3],&end,10);
            REQUIRE(!errno&&pid&&end&&*end==L'\0');
            return child_main(argv[2],static_cast<DWORD>(pid));
        }
        REQUIRE(argc==1);
        parent_main();
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<"\n";
        return 1;
    }
}
