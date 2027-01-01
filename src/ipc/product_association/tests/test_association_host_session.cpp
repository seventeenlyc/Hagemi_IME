#include "association_host_session.hpp"
#include "timed_association_host.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <condition_variable>
#include <atomic>
#include <new>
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
        // Script only host-thread clock reads; background dispatcher keeps
        // reading the same monotonic atomic clock until the final host check.
        if(std::this_thread::get_id()==owner_&&armed_&&++reads_==2){
            now.store(target_);armed_=false;stepped_=true;
        }
        return now.load();
    }
    void arm(std::uint64_t target){target_=target;reads_=0;armed_=true;stepped_=false;}
    bool stepped() const noexcept {return stepped_;}
    mutable std::atomic<std::uint64_t> now{1000};
private:
    const std::thread::id owner_=std::this_thread::get_id();
    mutable bool armed_=false,stepped_=false;
    mutable unsigned reads_=0;
    std::uint64_t target_=0;
};
class CountTransport final : public ph::IHttpTransport {
public:
    ph::HttpResponse execute(const ph::ValidatedHttpRequest& r,const ph::CancelToken& token) override {
        ++calls;
        return inner_.execute(r,token);
    }
    std::atomic<unsigned> calls{0};
private: fixture::FixtureTransport inner_;
};
// Only the synthetic host owner instantiates this type; every ordinary
// query and the actual timed dispatcher/timer are inherited unchanged.
// Throw from precisely the binding lookup before nested host output wiping.
class FaultingTimedAuthority : public TimedFocusAuthority {
public:
    using TimedFocusAuthority::TimedFocusAuthority;
    static inline std::atomic<bool> fail_next{false};
    pr::RuntimeAuthorityStamp current_stamp(std::uint64_t s,std::uint64_t r) {
        if(fail_next.exchange(false))throw std::bad_alloc();
        return TimedFocusAuthority::current_stamp(s,r);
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
    auto wire=std::make_shared<fixture::RealWire>();
    auto transport=std::make_shared<CountTransport>();
    pr::RuntimeLimits limits;limits.candidate_ttl_ms=200;
    ai::ProviderWorkerSession worker(settings,secret_store,wire,transport,limits);
    as::AppSettings synthetic;
    synthetic.ai_features_enabled=true;synthetic.cloud_calls_enabled=true;
    synthetic.provider=as::ProviderChoice::GeminiApi;synthetic.model_id="fixture-gemini";
    REQUIRE(settings.save(synthetic).ok());
    REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
    {
    TrustedFocusGate gate(worker);
    FocusObservation obs{1,1000,1,4,5,DesktopState::NormalUnlocked,
        FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    REQUIRE(gate.observe(obs,1000)==FocusDecision::Authorized);
    auto stamp=gate.current_stamp(4,5,1000);
    REQUIRE(stamp.complete());
    Request r{stamp,4,5,1,"synthetic-host-1","ai"};
    auto authority=[&](){return HostSelectionAuthority{r.stamp,r.session_id,r.revision_id,r.request_seq,r.request_id,true};};
    OfflineAssociationDispatcher dispatcher(worker,true);
    FakeClock clock;
    FocusBoundOfflineDispatcher bound(gate,dispatcher,clock);
    std::vector<std::string> out{"stale"};
    {
        AssociationHostSession disabled(gate,bound,clock);
        REQUIRE(!disabled.submit(r,500)&&!disabled.poll(authority(),out));
        REQUIRE(out.empty()&&transport->calls==0);
    }
    AssociationHostSession session(gate,bound,clock,true);
    auto wait_display=[&](){
        std::optional<HostSelectionLease::DisplayTicket> display;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!(display=session.poll(authority(),out))&&std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(display.has_value());
        REQUIRE(out==std::vector<std::string>({"AI 助手","AI 输入法"}));
        return *display;
    };
    REQUIRE(session.submit(r,500));
    auto first=wait_display();
    REQUIRE(!session.select(first,0,false,authority()));
    REQUIRE(!session.select(first,8,true,authority()));
    ++r.request_seq;r.request_id="synthetic-host-2";
    REQUIRE(session.submit(r,500));
    auto second=wait_display();
    REQUIRE(!session.select(first,0,true,authority())); // old display same slot
    auto selected=session.select(second,1,true,authority());
    REQUIRE(selected.has_value());
    REQUIRE(!session.poll(authority(),out)&&out.empty()); // selected not redisplayed
    std::string text;
    REQUIRE(session.consume(*selected,authority(),text)&&text=="AI 输入法");
    REQUIRE(!session.consume(*selected,authority(),text)&&text.empty());
    ++r.request_seq;r.request_id="synthetic-host-3";
    REQUIRE(session.submit(r,500));
    auto third=wait_display();
    selected=session.select(third,0,true,authority());REQUIRE(selected.has_value());
    // Only the source gate revokes; host claim still has old stamp/permission.
    gate.invalidate(2,1001);clock.now=1001;
    REQUIRE(!session.consume(*selected,authority(),text)&&text.empty());
    REQUIRE(!session.submit(r,500));
    obs={3,1002,2,4,6,DesktopState::NormalUnlocked,FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    clock.now=1002;
    REQUIRE(gate.observe(obs,1002)==FocusDecision::Authorized);
    r.stamp=gate.current_stamp(4,6,1002);r.revision_id=6;
    ++r.request_seq;r.request_id="synthetic-host-4";
    REQUIRE(session.submit(r,10));
    auto fourth=wait_display();
    clock.now=1012;
    REQUIRE(!session.select(fourth,0,true,authority()));
    REQUIRE(!session.poll(authority(),out)&&out.empty());
    ++r.request_seq;r.request_id="synthetic-host-5";
    REQUIRE(session.submit(r,500));
    auto fifth=wait_display();
    auto invalid=authority();invalid.sequence++;
    REQUIRE(!session.select(fifth,0,true,invalid));
    REQUIRE(!session.poll(authority(),out)&&out.empty());
    REQUIRE(transport->calls==5);
    // Worker candidate TTL is <=200ms, host budget 700ms, focus freshness
    // 1000ms. Advance 300ms only on the second host sample; no focus expiry
    // or host deadline can explain these three denials.
    auto fresh_request=[&](const char* id){
        obs.sequence++;obs.sampled_at_ms=clock.now.load();
        REQUIRE(gate.observe(obs,obs.sampled_at_ms)==FocusDecision::Authorized);
        r.stamp=gate.current_stamp(4,6,obs.sampled_at_ms);
        ++r.request_seq;r.request_id=id;
        REQUIRE(session.submit(r,700));
        return obs.sampled_at_ms+300;
    };
    auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    auto advance_to=fresh_request("synthetic-host-expiry-display");
    do {
        clock.arm(advance_to);
        auto expired_display=session.poll(authority(),out);
        REQUIRE(!expired_display&&out.empty());
        if(!clock.stepped())std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while(!clock.stepped()&&std::chrono::steady_clock::now()<end);
    REQUIRE(clock.stepped()&&gate.allows(r,advance_to));
    REQUIRE(!session.poll(authority(),out)&&out.empty());

    advance_to=fresh_request("synthetic-host-expiry-select");
    auto expiring_selection=wait_display();
    clock.arm(advance_to);
    REQUIRE(!session.select(expiring_selection,0,true,authority()));
    REQUIRE(clock.stepped()&&gate.allows(r,advance_to));
    REQUIRE(!session.poll(authority(),out)&&out.empty());

    advance_to=fresh_request("synthetic-host-expiry-consume");
    auto expiring_consumption=wait_display();
    selected=session.select(expiring_consumption,0,true,authority());
    REQUIRE(selected.has_value());
    clock.arm(advance_to);
    text="discard";
    REQUIRE(!session.consume(*selected,authority(),text)&&text.empty());
    REQUIRE(clock.stepped()&&gate.allows(r,advance_to));
    REQUIRE(!session.consume(*selected,authority(),text)&&text.empty());
    REQUIRE(transport->calls==8);
    }
    // A single timed host owns focus, derives the exact request binding and
    // uses the same timed authority in queue dispatch, display and selection.
    transport->calls=0;
    FakeClock time;
    FocusObservation sample{1,1000,1,9,1,DesktopState::NormalUnlocked,
        FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
    {
        TimedAssociationHost disabled(worker,time);
        REQUIRE(disabled.observe(sample)==FocusDecision::Denied);
        REQUIRE(!disabled.submit("ai",500)&&transport->calls==0);
    }
    {
        TimedAssociationHost owner(worker,time,true);
        std::vector<std::string> candidates{"old"};
        REQUIRE(!owner.submit("ai",500));
        REQUIRE(!owner.poll(candidates)&&candidates.empty()&&transport->calls==0);
        REQUIRE(owner.observe(sample)==FocusDecision::Authorized);
        std::uint64_t deadline=0;
        auto wait=[&](){
            std::optional<HostSelectionLease::DisplayTicket> display;
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!(display=owner.poll(candidates,&deadline))&&std::chrono::steady_clock::now()<until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            REQUIRE(display&&candidates==std::vector<std::string>({"AI 助手","AI 输入法"}));
            return *display;
        };
        REQUIRE(owner.submit("ai",500));
        auto stale=wait();
        REQUIRE(!owner.select(stale,0,false));
        REQUIRE(!owner.submit("invalid/context",500));
        REQUIRE(!owner.poll(candidates)&&candidates.empty());
        time.now=1990; // focus sampled at 1000 expires at 2000
        REQUIRE(owner.submit("ai",500));
        auto fresh=wait();
        REQUIRE(deadline>2000); // exact defensive TTL still valid at focus expiry
        REQUIRE(!owner.select(stale,0,true));
        auto selected=owner.select(fresh,1,true);REQUIRE(selected);
        // Advance only the shared fixture clock, not any host API: the
        // independent timed authority must revoke the actual worker lease.
        time.now=2000;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(worker.current_view().stamp.complete()&&std::chrono::steady_clock::now()<until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(!worker.current_view().stamp.complete());
        std::string edit="old";
        REQUIRE(time.now.load()<deadline);
        REQUIRE(!owner.consume(*selected,edit)&&edit.empty());
        REQUIRE(!owner.submit("ai",500));
        sample={2,2000,2,9,2,DesktopState::NormalUnlocked,
            FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        REQUIRE(owner.observe(sample)==FocusDecision::Authorized);
        REQUIRE(owner.submit("ai",500));
        auto recovered=wait();
        REQUIRE(!owner.select(fresh,0,true));
        selected=owner.select(recovered,0,true);REQUIRE(selected);
        REQUIRE(owner.consume(*selected,edit)&&edit=="AI 助手");
        REQUIRE(!owner.consume(*selected,edit)&&edit.empty());
        REQUIRE(owner.submit("ai",500));
        auto before_reload=wait();
        REQUIRE(worker.reload()==ai::WorkerReloadStatus::Applied);
        REQUIRE(!owner.select(before_reload,0,true));
        REQUIRE(!owner.submit("ai",500)); // new generation requires fresh evidence
        ++sample.sequence;++sample.revision_id;
        REQUIRE(owner.observe(sample)==FocusDecision::Authorized);
        REQUIRE(owner.submit("ai",500));
        auto denied=wait();
        sample.sequence++;sample.privacy=PrivacyState::Unknown;
        REQUIRE(owner.observe(sample)==FocusDecision::Denied);
        REQUIRE(!owner.select(denied,0,true));
        REQUIRE(!owner.poll(candidates)&&candidates.empty());
        REQUIRE(!owner.submit("ai",500)&&transport->calls==5);
    }
    // Fault deterministically during the actual host's authority binding
    // lookup. Verify output erasure and retirement before any nested
    // display/select/consume operation could execute.
    {
        FakeClock clock;
        TimedAssociationHostOwner<FaultingTimedAuthority> owner(worker,clock,true);
        FocusObservation sample{1,1000,1,15,1,DesktopState::NormalUnlocked,
            FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        std::vector<std::string> candidates;
        std::uint64_t deadline=0;
        auto prepare=[&](){
            REQUIRE(owner.observe(sample)==FocusDecision::Authorized);
            REQUIRE(owner.submit("ai",500));
            std::optional<HostSelectionLease::DisplayTicket> display;
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!(display=owner.poll(candidates,&deadline))&&std::chrono::steady_clock::now()<until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            REQUIRE(display&&candidates.size()==2&&deadline>clock.now.load());
            return *display;
        };
        auto d1=prepare();
        FaultingTimedAuthority::fail_next=true;
        REQUIRE(!owner.poll(candidates,&deadline)&&candidates.empty()&&deadline==0);
        REQUIRE(!worker.current_view().stamp.complete());
        REQUIRE(!owner.select(d1,0,true)&&!owner.submit("ai",500));
        ++sample.sequence;++sample.focus_instance;
        auto d2=prepare();
        auto ticket=owner.select(d2,1,true);REQUIRE(ticket);
        std::string text="old caller edit";
        FaultingTimedAuthority::fail_next=true;
        REQUIRE(!owner.consume(*ticket,text)&&text.empty());
        REQUIRE(!worker.current_view().stamp.complete());
        REQUIRE(!owner.consume(*ticket,text)&&text.empty());
        ++sample.sequence;++sample.focus_instance;
        auto d3=prepare();
        FaultingTimedAuthority::fail_next=true;
        REQUIRE(!owner.select(d3,0,true)&&!worker.current_view().stamp.complete());
        REQUIRE(!owner.poll(candidates,&deadline)&&candidates.empty()&&deadline==0);
        ++sample.sequence;++sample.focus_instance;
        auto d4=prepare();
        ticket=owner.select(d4,0,true);REQUIRE(ticket);
        REQUIRE(owner.consume(*ticket,text)&&text=="AI 助手");
    }
    // Real isolated file reload and independent timer: shorter config lease
    // expires while both focus and candidate are still valid. No caller
    // poll/tick/revoke is involved in withdrawing the Worker authority.
    {
        FakeClock clock;
        TimedAssociationHost owner(worker,clock,true,AssociationSettingsMode::ExplicitBoundLease);
        FocusObservation sample{1,1000,1,42,1,DesktopState::NormalUnlocked,
            FieldState::OrdinaryText,PrivacyState::NormalWindow,true};
        REQUIRE(!worker.current_view().enabled);
        REQUIRE(owner.observe(sample)==FocusDecision::Denied);
        REQUIRE(!owner.submit("ai",500));
        REQUIRE(owner.reload_settings(100)==ai::WorkerReloadStatus::Applied);
        REQUIRE(owner.observe(sample)==FocusDecision::StaleObservation);
        ++sample.sequence;
        auto ready=[&](){
            REQUIRE(owner.observe(sample)==FocusDecision::Authorized);
            REQUIRE(owner.submit("ai",500));
            std::vector<std::string> candidates;
            std::uint64_t deadline=0;
            std::optional<HostSelectionLease::DisplayTicket> display;
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!(display=owner.poll(candidates,&deadline))&&std::chrono::steady_clock::now()<until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            REQUIRE(display&&candidates.size()==2&&deadline>clock.now.load());
            return std::make_pair(*display,deadline);
        };
        const auto first=ready();
        auto selected=owner.select(first.first,1,true);REQUIRE(selected);
        REQUIRE(first.second>1100);
        clock.now=1100;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(worker.current_view().enabled&&std::chrono::steady_clock::now()<until)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(!worker.current_view().enabled);
        std::string text="old";
        REQUIRE(!owner.consume(*selected,text)&&text.empty());
        REQUIRE(!owner.submit("ai",500));
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        ++sample.sequence;++sample.focus_instance;sample.sampled_at_ms=1100;
        const auto second=ready();
        REQUIRE(!owner.select(first.first,1,true));
        // An identical successful reload must revoke an old preview too.
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        REQUIRE(!owner.select(second.first,1,true));
        REQUIRE(!owner.submit("ai",500));
        ++sample.sequence;++sample.focus_instance;
        auto third=ready();selected=owner.select(third.first,1,true);REQUIRE(selected);
        REQUIRE(owner.consume(*selected,text)&&text=="AI 输入法");
        REQUIRE(!owner.consume(*selected,text)&&text.empty());
        synthetic.ai_features_enabled=false;
        REQUIRE(settings.save(synthetic).ok());
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Disabled);
        REQUIRE(!worker.current_view().enabled&&!owner.submit("ai",500));
        synthetic.ai_features_enabled=true;
        REQUIRE(settings.save(synthetic).ok());
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::Applied);
        clock.now=1099;
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::RuntimeRejected);
        clock.now=1200;
        REQUIRE(owner.reload_settings(500)==ai::WorkerReloadStatus::RuntimeRejected);
        REQUIRE(!worker.current_view().enabled);
    }
    std::cout<<"Actual offline host session exact latest display and one-use explicit selection, focus revoke, deadline and binding PASS\n";
}
