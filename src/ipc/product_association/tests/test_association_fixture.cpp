#include "offline_association_dispatcher.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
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
    auto transport=std::make_shared<fixture::FixtureTransport>(&calls);
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=1000;
    ai::ProviderWorkerSession worker(settings,secret_store,wire,transport,limits);
    REQUIRE(!worker.current_view().enabled&&calls==0);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    REQUIRE(worker.update_host_context({4,5,true,pw::ContextAuthState::AuthorizedMinimal}));
    auto view=worker.current_view();
    REQUIRE(view.enabled&&view.stamp.complete());
    Request request{view.stamp,4,5,1,"synthetic-request-1","ai"};
    std::string message,reply;
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,request,message));
    OfflineAssociationDispatcher disabled(worker);
    OfflineAssociationDispatcher dispatch(worker,true);
    ph::CancelToken token;
    REQUIRE(disabled.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Disabled&&reply.empty()&&calls==0);
    REQUIRE(dispatch.dispatch(SuggestionRole::Denied,message,token,reply)==DispatchStatus::Disabled&&reply.empty()&&calls==0);
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,message+" trailing",token,reply)==DispatchStatus::InvalidRequest&&reply.empty()&&calls==0);
    ph::CancelToken stopped;stopped.cancel();
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,message,stopped,reply)==DispatchStatus::Cancelled&&reply.empty()&&calls==0);
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Reply&&calls==1);
    ReplyGate host(request,1000,1800);
    Reply candidates;
    REQUIRE(host.receive(reply,view.stamp,4,5,request.request_seq,request.request_id,1001,candidates));
    REQUIRE(candidates.candidates==std::vector<std::string>({"AI 助手","AI 输入法"}));
    REQUIRE(!candidates.direct_commit_allowed&&candidates.expires_at_host_ms<=1800);
    REQUIRE(!host.receive(reply,view.stamp,4,5,request.request_seq,request.request_id,1002,candidates));
    // A real Worker result already serialized for request 1 must not survive
    // request 2 at the same context stamp/session/revision.
    auto newer=request;newer.request_seq=2;newer.request_id="synthetic-request-2";
    std::string newer_message,newer_reply;
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,newer,newer_message));
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,newer_message,token,newer_reply)==DispatchStatus::Reply&&calls==2);
    ReplyGate replaced(request,1000,1800),latest(newer,1000,1800);
    REQUIRE(!replaced.receive(reply,view.stamp,4,5,newer.request_seq,newer.request_id,1001,candidates)&&candidates.candidates.empty());
    REQUIRE(latest.receive(newer_reply,view.stamp,4,5,newer.request_seq,newer.request_id,1001,candidates));
    REQUIRE(!latest.receive(newer_reply,view.stamp,4,5,newer.request_seq,newer.request_id,1002,candidates)&&candidates.candidates.empty());
    REQUIRE(worker.revoke());
    auto after=worker.current_view();
    REQUIRE(!after.enabled);
    ReplyGate late(request,1000,1800);
    REQUIRE(!late.receive(reply,after.stamp,4,5,request.request_seq,request.request_id,1001,candidates)&&candidates.candidates.empty());
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale&&reply.empty()&&calls==2);
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    REQUIRE(worker.update_host_context({4,6,true,pw::ContextAuthState::Unknown}));
    REQUIRE(!worker.current_view().stamp.complete());
    REQUIRE(dispatch.dispatch(SuggestionRole::AuthorizedSuggestion,message,token,reply)==DispatchStatus::Stale&&reply.empty()&&calls==2);
    std::cout<<"actual WorkerSession + pinned real wire + synthetic in-memory credential/transport + association reply gate PASS\n";
}
