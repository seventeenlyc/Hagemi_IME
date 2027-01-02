#include "offline_association_dispatcher.hpp"
#include "timed_focus_authority.hpp"
#include "native_synthetic_session.hpp"
#include "native_preview_expiry.hpp"
#include "native_fixture_pipe_protocol.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <functional>
#include <atomic>
#include <thread>
namespace pa=hagemi::ipc::product_association;
namespace fixture=hagemi::ai::fixture;
namespace as=hagemi::app_settings;
namespace cs=hagemi::config_store;
namespace pw=hagemi::provider_wire;
namespace pr=hagemi::provider_runtime;
using namespace pa;
#define REQUIRE(x) do { if(!(x)){std::cerr<<"fixture check failed at "<<__LINE__<<"\n";std::abort();} } while(false)

struct TempSettings {
    std::filesystem::path root;
    TempSettings(){
        const auto epoch=std::chrono::steady_clock::now().time_since_epoch().count();
        for(unsigned i=0;i<32;++i){
            auto path=std::filesystem::temp_directory_path()/("hagemi-assoc-fixture-"+std::to_string(epoch)+"-"+std::to_string(i));
            std::error_code ec;
            if(std::filesystem::create_directory(path,ec)){root=std::move(path);break;}
        }
        REQUIRE(!root.empty());
    }
    ~TempSettings(){
        std::error_code ec;
        std::filesystem::remove(root/"settings.cfg",ec);
        std::filesystem::remove(root,ec);
    }
};
class FakeClock final : public IFocusClock {
public:
    std::uint64_t now_ms() const noexcept override {
        // Only the owner-thread's second sample (post-read) steps the
        // clock; the independent timer sees the same atomic time.
        if(std::this_thread::get_id()==owner_&&armed_&&++reads_==2) {
            now.store(target_);armed_=false;stepped_=true;
        }
        return now.load();
    }
    void arm(std::uint64_t target){target_=target;reads_=0;armed_=true;stepped_=false;}
    bool stepped()const noexcept{return stepped_;}
    mutable std::atomic<std::uint64_t> now{1000};
private:
    const std::thread::id owner_=std::this_thread::get_id();
    mutable bool armed_=false,stepped_=false;
    mutable unsigned reads_=0;
    std::uint64_t target_=0;
};
class HookTransport final : public ph::IHttpTransport {
public:
    explicit HookTransport(unsigned* calls):inner_(calls){}
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,const ph::CancelToken& tok) override {
        auto response=inner_.execute(req,tok);
        if (hook) hook();
        cancelled_after_hook = tok.is_cancelled();
        return response;
    }
    std::function<void()> hook;
    bool cancelled_after_hook=false;
private:
    fixture::FixtureTransport inner_;
};
int main(){
    {
        namespace pipe=pa::native_fixture_pipe;
        REQUIRE(pipe::command_for("n")==pipe::kN);
        REQUIRE(pipe::command_for("ni")==pipe::kNi);
        REQUIRE(pipe::command_for("nihao").empty()&&pipe::command_for("realinput").empty());
        REQUIRE(pipe::decode_command("HAGEMI-NATIVE-FIXTURE/1 NI extra").empty());
        std::string body="old";
        REQUIRE(!pipe::worker_reply("HAGEMI-NATIVE-FIXTURE/1 NI extra",body)&&body.empty());
        REQUIRE(pipe::worker_reply(pipe::kN,body));
        const auto empty=pw::parse_response(pw::ProviderKind::OpenAiCompatible,"native-pipe",false,body);
        REQUIRE(empty.ok&&empty.candidates.empty());
        REQUIRE(pipe::worker_reply(pipe::kNi,body));
        const auto reply=pw::parse_response(pw::ProviderKind::OpenAiCompatible,"native-pipe",false,body);
        REQUIRE(reply.ok&&reply.candidates==std::vector<std::string>({"你好呀","你好，请问"}));
    }
    {
        // Same composing text at the exact expiry and on the next update:
        // the legacy latch remains set, and there is no second submission.
        bool sent=true;
        std::string preedit="ni";
        std::uint64_t epoch=7,expires=1500;
        std::vector<std::string> preview{"synthetic"};
        unsigned submitted=1,legacy_cancels=0,modern_cancels=0;
        auto update=[&](bool modern,std::uint64_t now){
            if(!sent){++submitted;sent=true;expires=now+500;}
            return expire_native_preview(sent,modern,now,expires,preview,
                [&]{++legacy_cancels;},[&]{
                    ++modern_cancels;sent=false;preedit.clear();
                    preview.clear();expires=0;++epoch;
                });
        };
        REQUIRE(!update(false,1499)&&preview.size()==1);
        REQUIRE(update(false,1500)&&preview.empty());
        REQUIRE(update(false,1501)&&preview.empty());
        REQUIRE(sent&&preedit=="ni"&&epoch==7&&expires==1500);
        REQUIRE(submitted==1&&legacy_cancels==2&&modern_cancels==0);
        preview={"synthetic"};
        REQUIRE(update(true,1502)&&preview.empty());
        REQUIRE(!sent&&preedit.empty()&&epoch==8&&expires==0);
        REQUIRE(submitted==1&&modern_cancels==1);
    }
    {
        TempSettings root;
        FakeClock clock;
        NativeSyntheticSession native(root.root,clock);
        REQUIRE(native.observe(true,1,1));
        REQUIRE(!native.submit("realinput")); // never accepted into the fixture
        REQUIRE(native.observe(true,2,2));
        REQUIRE(native.submit("ni"));
        std::vector<std::string> candidates;
        std::uint64_t deadline=0;
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!native.poll(candidates,deadline)&&std::chrono::steady_clock::now()<end)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(candidates==std::vector<std::string>({"你好呀","你好，请问"}));
        REQUIRE(deadline>clock.now_ms()&&deadline<=clock.now_ms()+500);
        REQUIRE(!native.observe(false,2,2)); // positive scope was revoked
        std::string selected;
        REQUIRE(!native.consume(0,candidates[0],selected)&&selected.empty());
        REQUIRE(native.observe(true,3,3)&&native.submit("ni"));
        const auto end2=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!native.poll(candidates,deadline)&&std::chrono::steady_clock::now()<end2)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(candidates.size()==2);
        REQUIRE(native.observe(true,3,3));
        REQUIRE(native.consume(0,candidates[0],selected)&&selected=="你好呀");
        REQUIRE(!native.consume(0,candidates[0],selected)&&selected.empty());
    }

    TempSettings temp;
    as::AppSettingsStore settings(temp.root,temp.root/"settings.cfg");
    auto store=std::make_shared<cs::InMemoryConfigStore>();
    cs::SecretBuffer secret;
    REQUIRE(cs::SecretBuffer::try_from_string(fixture::kGeminiFixtureKey,secret));
    REQUIRE(store->write({"gemini","api_key"},secret).status==cs::StoreStatus::Ok);
    secret.clear();
    unsigned calls=0;
    auto wire=std::make_shared<fixture::RealWire>();
    auto transport=std::make_shared<HookTransport>(&calls);
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=1000;
    ai::ProviderWorkerSession worker(settings,store,wire,transport,limits);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    FakeClock clock;
    {
        TimedFocusAuthority disabled(worker,clock);
        FocusObservation positive{1,1000,1,4,5,DesktopState::NormalUnlocked,
                                  FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        REQUIRE(disabled.observe(positive)==FocusDecision::Denied);
        REQUIRE(!disabled.current_stamp(4,5).complete());
        std::string unused; ph::CancelToken token;
        REQUIRE(disabled.dispatch(SuggestionRole::AuthorizedSuggestion,"",token,unused)==DispatchStatus::Disabled);
        REQUIRE(calls==0);
    }
    {
        TimedFocusAuthority owner(worker,clock,true);
        FocusObservation obs{1,1000,1,4,5,DesktopState::NormalUnlocked,
                             FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        REQUIRE(owner.observe(obs)==FocusDecision::Authorized);
        const auto first=owner.current_stamp(4,5);
        REQUIRE(first.complete());
        Request request{first,4,5,1,"synthetic-timer-thread","ai"};
        std::string message,reply;
        ph::CancelToken token;
        REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
        // Remain inside fake transport: the independent timer must revoke
        // without any dispatch-return path, tick, or host input callback.
        transport->hook=[&]{
            clock.now=2000;
            auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(worker.current_view().stamp.complete() &&
                  std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            REQUIRE(!worker.current_view().stamp.complete());
        };
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
        REQUIRE(reply.empty()&&calls==1&&transport->cancelled_after_hook);
        transport->hook={};
        // New time and generation; old messages are denied, fresh ones pass.
        clock.now=2001;obs.sequence=2;obs.sampled_at_ms=2001;
        REQUIRE(owner.observe(obs)==FocusDecision::Authorized);
        const auto second=owner.current_stamp(4,5);
        REQUIRE(second.complete()&&!same_authority(first,second));
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
        request={second,4,5,2,"synthetic-timer-fresh","ai"};
        REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Reply);
        REQUIRE(calls==2&&!reply.empty());
        // Leave authorization active; destruction must revoke and join.
    }
    REQUIRE(!worker.current_view().stamp.complete()&&calls==2);
    // A short settings lease revokes and cancels the actual in-flight
    // transport without any host API while focus is still fresh.
    {
        clock.now=3000;
        TimedFocusAuthority owner(worker,clock,true,AssociationSettingsMode::ExplicitBoundLease);
        REQUIRE(owner.reload_settings(100)==ai::WorkerReloadStatus::Applied);
        FocusObservation obs{1,3000,1,4,5,DesktopState::NormalUnlocked,
                             FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        REQUIRE(owner.observe(obs)==FocusDecision::Authorized);
        const auto stamp=owner.current_stamp(4,5);
        REQUIRE(stamp.complete());
        Request request{stamp,4,5,1,"synthetic-settings-expiry","ai"};
        std::string message,reply;
        ph::CancelToken token;
        REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
        transport->hook=[&]{
            clock.now=3100;
            auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(worker.current_view().enabled&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            REQUIRE(!worker.current_view().enabled);
        };
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
        REQUIRE(reply.empty()&&calls==3&&transport->cancelled_after_hook);
        transport->hook={};
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        obs.sequence++;obs.focus_instance++;obs.sampled_at_ms=3100;
        REQUIRE(owner.observe(obs)==FocusDecision::Authorized);
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
        request={owner.current_stamp(4,5),4,5,2,"synthetic-settings-recovery","ai"};
        REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Reply);
        REQUIRE(calls==4&&!reply.empty());
        // A missing real settings file revokes before load and cannot leave
        // the previous successful provider generation active.
        REQUIRE(std::filesystem::remove(temp.root/"settings.cfg"));
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::SettingsUnavailable);
        REQUIRE(!worker.current_view().enabled);
        REQUIRE(owner.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
        REQUIRE(reply.empty()&&calls==4);
    }
    // Independent invalid TTL, overflow and read-completion boundary
    // regressions with a valid real isolated settings file. A successful
    // read must not establish a lease whose entire lifetime is exhausted.
    {
        REQUIRE(settings.save(synthetic).ok());
        clock.now=4000;
        TimedFocusAuthority owner(worker,clock,true,AssociationSettingsMode::ExplicitBoundLease);
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        REQUIRE(owner.reload_settings(0)==ai::WorkerReloadStatus::RuntimeRejected);
        REQUIRE(!worker.current_view().enabled);
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        REQUIRE(owner.reload_settings(10001)==ai::WorkerReloadStatus::RuntimeRejected);
        REQUIRE(!worker.current_view().enabled);
        clock.arm(4100);
        REQUIRE(owner.reload_settings(100)==ai::WorkerReloadStatus::RuntimeRejected);
        REQUIRE(clock.stepped()&&!worker.current_view().enabled);
        REQUIRE(owner.reload_settings(1)==ai::WorkerReloadStatus::Applied);
        clock.now=(std::numeric_limits<std::uint64_t>::max)()-9;
        REQUIRE(owner.reload_settings(10)==ai::WorkerReloadStatus::RuntimeRejected);
        REQUIRE(!worker.current_view().enabled&&calls==4);
    }
    std::cout<<"Independent backend focus timer cancellation and joined teardown PASS\n";
}
