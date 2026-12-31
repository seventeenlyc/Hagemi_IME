#include "latest_association_queue.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <condition_variable>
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
class BlockingTransport final : public ph::IHttpTransport {
public:
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,const ph::CancelToken& tok) override {
        auto response=inner_.execute(req,tok);
        std::unique_lock<std::mutex> lock(mutex_);
        const auto n=++calls_;
        wake_.notify_all();
        if(n==1||n==3) {
            REQUIRE(wake_.wait_for(lock,std::chrono::seconds(5),[&]{return released_>=n;}));
            if(tok.is_cancelled()) ++cancelled_;
            wake_.notify_all();
        }
        return response;
    }
    void wait_for_call(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex_);
        REQUIRE(wake_.wait_for(lock,std::chrono::seconds(5),[&]{return calls_>=n;}));
    }
    void wait_for_cancelled(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex_);
        REQUIRE(wake_.wait_for(lock,std::chrono::seconds(5),[&]{return cancelled_>=n;}));
    }
    void release(unsigned n) {
        std::lock_guard<std::mutex> lock(mutex_);
        released_=n;wake_.notify_all();
    }
    unsigned calls(){std::lock_guard<std::mutex> lock(mutex_);return calls_;}
    unsigned cancelled(){std::lock_guard<std::mutex> lock(mutex_);return cancelled_;}
private:
    fixture::FixtureTransport inner_;
    std::mutex mutex_;
    std::condition_variable wake_;
    unsigned calls_=0,released_=0,cancelled_=0;
};

int main(){
    TempSettings temp;
    as::AppSettingsStore settings(temp.root,temp.root/"settings.cfg");
    auto secret_store=std::make_shared<cs::InMemoryConfigStore>();
    cs::SecretBuffer secret;
    REQUIRE(cs::SecretBuffer::try_from_string(fixture::kGeminiFixtureKey,secret));
    REQUIRE(secret_store->write({"gemini","api_key"},secret).status==cs::StoreStatus::Ok);
    secret.clear();
    auto wire=std::make_shared<fixture::RealWire>();
    auto transport=std::make_shared<BlockingTransport>();
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=1000;
    ai::ProviderWorkerSession worker(settings,secret_store,wire,transport,limits);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    TrustedFocusGate gate(worker);
    FocusObservation obs{1,1000,1,4,5,DesktopState::NormalUnlocked,
         FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    REQUIRE(gate.observe(obs,1000)==FocusDecision::Authorized);
    const auto stamp=gate.current_stamp(4,5,1000);
    REQUIRE(stamp.complete());
    Request first{stamp,4,5,1,"synthetic-queue-1","ai"};
    auto middle=first, latest=first, fourth=first;
    middle.request_seq=2;middle.request_id="synthetic-queue-2";
    latest.request_seq=3;latest.request_id="synthetic-queue-3";
    fourth.request_seq=4;fourth.request_id="synthetic-queue-4";
    OfflineAssociationDispatcher dispatcher(worker,true);
    FakeClock clock;
    FocusBoundOfflineDispatcher bound(gate,dispatcher,clock);
    std::string reply="discard";
    {
        LatestAssociationQueue disabled(bound);
        REQUIRE(!disabled.submit(SuggestionRole::AuthorizedSuggestion,first));
        REQUIRE(!disabled.take(1,reply)&&reply.empty()&&transport->calls()==0);
    }
    {
        LatestAssociationQueue queue(bound,true);
        const auto a=queue.submit(SuggestionRole::AuthorizedSuggestion,first);
        REQUIRE(a);
        transport->wait_for_call(1);
        // Provider is blocked waiting on explicit release: both submissions
        // and polling complete without waiting for IO.
        const auto b=queue.submit(SuggestionRole::AuthorizedSuggestion,middle);
        const auto c=queue.submit(SuggestionRole::AuthorizedSuggestion,latest);
        REQUIRE(a<b&&b<c);
        REQUIRE(!queue.take(a,reply)&&!queue.take(b,reply)&&!queue.take(c,reply));
        transport->release(1);
        transport->wait_for_call(2);
        std::optional<DispatchStatus> result;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!(result=queue.take(c,reply))&&std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(result==DispatchStatus::Reply&&transport->calls()==2&&transport->cancelled()==1);
        ReplyGate display(latest,1000,1800);
        Reply candidates;
        REQUIRE(display.receive(reply,gate.current_stamp(4,5,1000),4,5,latest.request_seq,latest.request_id,1001,candidates));
        REQUIRE(candidates.candidates==std::vector<std::string>({"AI 助手","AI 输入法"}));
        REQUIRE(!queue.take(c,reply)&&reply.empty());
        const auto d=queue.submit(SuggestionRole::AuthorizedSuggestion,fourth);
        REQUIRE(d>c);
        transport->wait_for_call(3);
        queue.revoke();
        REQUIRE(gate.allows(fourth,1000)); // focus still valid: queue-only cancellation
        REQUIRE(!queue.take(d,reply)&&reply.empty());
        transport->release(3);
        transport->wait_for_cancelled(2);
        REQUIRE(gate.allows(fourth,1000));
        auto fifth=fourth;fifth.request_seq=5;fifth.request_id="synthetic-queue-5";
        const auto e=queue.submit(SuggestionRole::AuthorizedSuggestion,fifth);
        REQUIRE(e>d);
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!queue.has_completed(e)&&std::chrono::steady_clock::now()<end)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(queue.has_completed(e)&&transport->calls()==4);
        // An unconsumed completed reply is erased by a rejected submission.
        REQUIRE(!queue.submit(SuggestionRole::Denied,first));
        REQUIRE(!queue.has_completed(e)&&!queue.take(e,reply)&&reply.empty());
        gate.invalidate(2,1000);
    } // owner joins, even if the final response arrives after revoke
    REQUIRE(transport->calls()==4&&transport->cancelled()==2);
    REQUIRE(!gate.current_stamp(4,5,1000).complete());
    std::cout<<"Actual offline Worker latest-only queue, in-flight cancel, skipped intermediate, exact latest reply, revoke and join PASS\n";
}
