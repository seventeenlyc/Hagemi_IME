#include "offline_association_dispatcher.hpp"
#include "trusted_focus_gate.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <functional>
#include <atomic>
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
    std::uint64_t now_ms() const noexcept override {return now.load();}
    std::atomic<std::uint64_t> now{1000};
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
    TempSettings temp;
    as::AppSettingsStore settings(temp.root,temp.root/"settings.cfg");
    auto secret_store=std::make_shared<cs::InMemoryConfigStore>();
    cs::SecretBuffer secret;
    REQUIRE(cs::SecretBuffer::try_from_string(fixture::kGeminiFixtureKey,secret));
    REQUIRE(secret_store->write({"gemini","api_key"},secret).status==cs::StoreStatus::Ok);
    secret.clear();
    unsigned calls=0;
    auto wire=std::make_shared<fixture::RealWire>();
    auto transport=std::make_shared<HookTransport>(&calls);
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=1000;
    ai::ProviderWorkerSession worker(settings,secret_store,wire,transport,limits);
    REQUIRE(!worker.current_view().enabled&&calls==0);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    TrustedFocusGate gate(worker);
    REQUIRE(!gate.current_stamp(4,5,1000).complete());
    FocusObservation obs{1,1000,1,4,5,DesktopState::NormalUnlocked,
                         FieldState::OrdinaryText,PrivacyState::Unknown,true};
    REQUIRE(gate.observe(obs,1000)==FocusDecision::Denied);
    REQUIRE(!worker.current_view().stamp.complete()&&calls==0);
    obs={2,1001,2,4,5,DesktopState::NormalUnlocked,
         FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    REQUIRE(gate.observe(obs,1001)==FocusDecision::Authorized);
    auto stamp=gate.current_stamp(4,5,1001);
    REQUIRE(stamp.complete()&&!gate.current_stamp(4,6,1001).complete());
    Request request{stamp,4,5,1,"synthetic-focus-1","ai"};
    REQUIRE(gate.allows(request,1001));
    OfflineAssociationDispatcher dispatcher(worker,true);
    FakeClock clock;
    clock.now=1001;
    FocusBoundOfflineDispatcher bound(gate,dispatcher,clock);
    std::string message,reply;
    ph::CancelToken token;
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
    REQUIRE(bound.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Reply&&calls==1);
    REQUIRE(gate.allows(request,1200));
    obs.sequence=3; obs.sampled_at_ms=1500;
    REQUIRE(gate.observe(obs,1500)==FocusDecision::Authorized);
    REQUIRE(same_authority(gate.current_stamp(4,5,1500),stamp));
    REQUIRE(gate.allows(request,2499));
    REQUIRE(!gate.tick(2500));
    REQUIRE(!worker.current_view().stamp.complete()&&!gate.allows(request,2500));
    // Fresh same-focus evidence after timeout publishes a new generation,
    // never restores old results or request authorization.
    obs.sequence=4;obs.sampled_at_ms=2501;
    REQUIRE(gate.observe(obs,2501)==FocusDecision::Authorized);
    REQUIRE(!gate.allows(request,2501));
    ReplyGate old_reply(request,1001,6000);Reply candidates;
    REQUIRE(!old_reply.receive(reply,gate.current_stamp(4,5,2501),4,5,request.request_seq,request.request_id,2501,candidates));
    // Focus loss retires exact focus identity; the ordered watermark rejects
    // late old events, even if someone tries to deliver a fresh timestamp.
    gate.invalidate(6,2502);
    obs.sequence=5;obs.sampled_at_ms=2503;
    REQUIRE(gate.observe(obs,2503)==FocusDecision::StaleObservation);
    obs.sequence=7;
    REQUIRE(gate.observe(obs,2503)==FocusDecision::StaleObservation);
    obs.sequence=8;obs.focus_instance=3;obs.revision_id=6;
    REQUIRE(gate.observe(obs,2503)==FocusDecision::Authorized);
    auto new_stamp=gate.current_stamp(4,6,2503);
    REQUIRE(new_stamp.complete()&&!same_authority(new_stamp,stamp));
    // Expiry during the provider call drops the reply. Even with no timer
    // callback, the post-dispatch gate checks an updated trusted clock.
    Request expiring{new_stamp,4,6,2,"synthetic-expiring","ai"};
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,expiring,message));
    clock.now=2503;
    transport->hook=[&]{clock.now=3503;};
    REQUIRE(bound.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
    REQUIRE(reply.empty()&&calls==2&&!worker.current_view().stamp.complete());
    transport->hook={};
    obs.sequence=9;obs.sampled_at_ms=3504;
    REQUIRE(gate.observe(obs,3504)==FocusDecision::Authorized);
    new_stamp=gate.current_stamp(4,6,3504);
    Request timed{new_stamp,4,6,3,"synthetic-timer","ai"};
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,timed,message));
    clock.now=3504;
    transport->hook=[&]{clock.now=4504;REQUIRE(!gate.tick(4504));};
    REQUIRE(bound.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale);
    REQUIRE(reply.empty()&&calls==3&&!worker.current_view().stamp.complete());
    REQUIRE(transport->cancelled_after_hook);
    transport->hook={};
    obs.sequence=10;obs.sampled_at_ms=4505;
    REQUIRE(gate.observe(obs,4505)==FocusDecision::Authorized);
    new_stamp=gate.current_stamp(4,6,4505);
    // A real reload changes the exact runtime stamp, not focus freshness.
    Request fresh{new_stamp,4,6,4,"synthetic-focus-2","ai"};
    REQUIRE(gate.allows(fresh,4505));
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    REQUIRE(!gate.allows(fresh,4505));
    // A higher sequence cannot roll revision backwards in one focus.
    obs.sequence=11;obs.sampled_at_ms=4506;obs.revision_id=5;
    REQUIRE(gate.observe(obs,4506)==FocusDecision::StaleObservation);
    REQUIRE(!worker.current_view().stamp.complete());
    // Every unsafe/unknown classification must fail closed independently.
    auto expect_denied=[&](FocusObservation sample){
        REQUIRE(gate.observe(sample,sample.sampled_at_ms)==FocusDecision::Denied);
        REQUIRE(!worker.current_view().stamp.complete());
        REQUIRE(!gate.current_stamp(sample.session_id,sample.revision_id,sample.sampled_at_ms).complete());
    };
    obs={12,4507,4,4,7,DesktopState::LockedOrSecure,FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.desktop=DesktopState::Unknown;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.desktop=DesktopState::NormalUnlocked;obs.field=FieldState::Password;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.field=FieldState::Sensitive;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.field=FieldState::Unknown;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.field=FieldState::OrdinaryText;obs.privacy=PrivacyState::PrivateWindow;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.privacy=PrivacyState::NormalWindow;obs.explicit_association_permission=false;expect_denied(obs);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;obs.explicit_association_permission=true;
    REQUIRE(gate.observe(obs,obs.sampled_at_ms-1)==FocusDecision::StaleObservation);
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;
    REQUIRE(gate.observe(obs,obs.sampled_at_ms)==FocusDecision::Authorized);
    // Independently isolate a generation change while the old reply is
    // demonstrably still within TTL (same session/revision and request ID).
    const auto start=obs.sampled_at_ms;
    auto before=gate.current_stamp(obs.session_id,obs.revision_id,start);
    Request active{before,obs.session_id,obs.revision_id,5,"synthetic-ttl-invalidation","ai"};
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,active,message));
    clock.now=start;
    REQUIRE(bound.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Reply&&calls==4);
    ReplyGate control(active,start,start+1000), stale_reply(active,start,start+1000);
    REQUIRE(control.receive(reply,before,active.session_id,active.revision_id,active.request_seq,active.request_id,start+3,candidates));
    REQUIRE(candidates.expires_at_host_ms>start+3&&!candidates.candidates.empty());
    gate.invalidate(++obs.sequence,start+1);
    ++obs.sequence;++obs.focus_instance;obs.sampled_at_ms=start+2;
    REQUIRE(gate.observe(obs,start+2)==FocusDecision::Authorized);
    auto after=gate.current_stamp(active.session_id,active.revision_id,start+3);
    REQUIRE(after.complete()&&!same_authority(before,after));
    REQUIRE(!stale_reply.receive(reply,after,active.session_id,active.revision_id,active.request_seq,active.request_id,start+3,candidates));
    REQUIRE(candidates.candidates.empty());
    REQUIRE(!gate.tick(obs.sampled_at_ms-1)); // monotonic rollback latches
    ++obs.sequence;++obs.focus_instance;++obs.sampled_at_ms;
    REQUIRE(gate.observe(obs,obs.sampled_at_ms)==FocusDecision::ClockFault);
    REQUIRE(!worker.current_view().stamp.complete()&&calls==4);
    std::cout<<"Trusted fresh focus, exact generation, fail-closed revocation and synthetic worker PASS\n";
}
