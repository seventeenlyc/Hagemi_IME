#pragma once

#include "agent_runtime/settings_bound_offline_agent.hpp"
#include "offline_voice_host.hpp"
#include "ipc/product_association/timed_association_host.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <stdexcept>
#include <condition_variable>
#include <thread>
#include <mutex>
#include <chrono>

namespace hagemi::ai_backend {

namespace ar=agent_runtime;
namespace vp=voice_provider;
namespace vs=voice_session;
namespace vc=voice_capture;
namespace lr=live_runtime;
namespace pa=ipc::product_association;
namespace ph=provider_http;

// One backend-owned, read-only, explicitly opted-in offline AI
// generation. These hosts are private: no independent reload or mutable
// settings publication can bypass the common revoke-before-read transaction.
// All public calls are serialized with optional idle cleanup; never use
// from a key/UI callback or re-enter from a synthetic callback. The borrowed clock, store and synthetic device
// outlive the owner. In IndependentIdleTimer mode synthetic adapters must
// tolerate serialized operations/close on different threads. They must not
// wait on public owner methods. Optional association uses only the isolated synthetic
// transport and in-memory fixture credentials; no actual network/device.
enum class AggregateExpiryMode { ManualFixtureTick, IndependentIdleTimer };

class OfflineAgentVoiceOwner final {
    class SharedClock final:public ar::ac::IClock,public vs::IClock,public pa::IFocusClock {
    public:
        explicit SharedClock(const ar::ac::IClock& source):source_(source){}
        std::uint64_t now_ms()const noexcept override{
            std::lock_guard<std::mutex> lock(mutex_);
            if(failed_)return 0;
            const auto now=source_.now_ms();
            if(!now||now<last_){failed_=true;return 0;}
            last_=now;return now;
        }
    private:
        const ar::ac::IClock& source_;
        mutable std::mutex mutex_;
        mutable std::uint64_t last_=0;
        mutable bool failed_=false;
    };
    class NoCredentials final:public config_store::IConfigStatusQuery {
    public:
        config_store::ConfigStatusResult query_status(const config_store::ConfigKey&)const override{
            return {config_store::StoreStatus::Unsupported,false,0};
        }
    };
public:
    struct ReloadResult {
        std::uint64_t generation=0;
        ar::AgentSettingsStatus agent=ar::AgentSettingsStatus::Rejected;
        vs::VoiceStatus voice=vs::VoiceStatus::InvalidInput;
        ai::WorkerReloadStatus association=ai::WorkerReloadStatus::Disabled;
    };
    OfflineAgentVoiceOwner(const ar::ac::IClock& clock,app_settings::AppSettingsStore& store,
                           vc::ICaptureDevice& device,ar::AsyncLocalAgent::Exchange synthetic={},
                           bool isolated_fixture_enabled=false,
                           std::shared_ptr<ph::IHttpTransport> synthetic_association={},
                           AggregateExpiryMode expiry=AggregateExpiryMode::ManualFixtureTick)
        :clock_(clock),store_(store),enabled_(isolated_fixture_enabled),
         agent_(clock_,store,std::move(synthetic),enabled_,ar::AgentExpiryMode::IndependentBackendTimer),
         voice_(clock_,store,device,enabled_){
        if(enabled_&&synthetic_association){
            auto creds=std::make_shared<config_store::InMemoryConfigStore>();
            config_store::SecretBuffer secret;
            if(!config_store::SecretBuffer::try_from_string(ai::fixture::kGeminiFixtureKey,secret)||
               creds->write({"gemini","api_key"},secret).status!=config_store::StoreStatus::Ok)
                throw std::runtime_error("isolated association fixture key");
            secret.clear();
            if(!config_store::SecretBuffer::try_from_string(ai::fixture::kOpenAiFixtureKey,secret)||
               creds->write({"openai","api_key"},secret).status!=config_store::StoreStatus::Ok)
                throw std::runtime_error("isolated association fixture key");
            secret.clear();
            worker_=std::make_unique<ai::ProviderWorkerSession>(
                store,std::move(creds),std::make_shared<ai::fixture::RealWire>(),std::move(synthetic_association));
            association_=std::make_unique<pa::TimedAssociationHost>(
                *worker_,clock_,true,pa::AssociationSettingsMode::ExplicitBoundLease);
        }
        if(enabled_&&expiry==AggregateExpiryMode::IndependentIdleTimer)
            timer_=std::thread([this]{idle_loop();});
    }
    ~OfflineAgentVoiceOwner(){
        {
            std::lock_guard<std::mutex> lock(mutex_);stop_=true;revoke_locked();
        }
        wake_.notify_all();
        if(timer_.joinable())timer_.join();
    }
    OfflineAgentVoiceOwner(const ar::ac::IClock&&,app_settings::AppSettingsStore&,vc::ICaptureDevice&,
                           ar::AsyncLocalAgent::Exchange={},bool=false,
                           std::shared_ptr<ph::IHttpTransport> ={},
                           AggregateExpiryMode=AggregateExpiryMode::ManualFixtureTick)=delete;
    OfflineAgentVoiceOwner(const OfflineAgentVoiceOwner&)=delete;
    OfflineAgentVoiceOwner& operator=(const OfflineAgentVoiceOwner&)=delete;

    ReloadResult reload(std::uint64_t ttl_ms){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!revoke_locked()||timer_fault_)return {};
        if(!enabled_)return {0,ar::AgentSettingsStatus::Disabled,vs::VoiceStatus::FeatureDisabled};
        const auto start=clock_.now_ms();
        if(!start)return {0,ar::AgentSettingsStatus::ClockFault,vs::VoiceStatus::ClockRollback};
        if(!ttl_ms||ttl_ms>ar::SettingsBoundOfflineAgent::kMaxSettingsTtlMs||
           ttl_ms>vs::kVoiceSettingsMaxTtlMs||ttl_ms>(std::numeric_limits<std::uint64_t>::max)()-start)
            return {};
        try{
            settings_control::Snapshot snapshot;
            if(!control_){control_.emplace(store_,credentials_);snapshot=control_->snapshot();}
            else snapshot=control_->reload();
            const auto deadline=start+ttl_ms;
            const auto after=clock_.now_ms();
            if(!after)return {0,ar::AgentSettingsStatus::ClockFault,vs::VoiceStatus::ClockRollback};
            if(!snapshot.generation||snapshot.generation<=highwater_)return {};
            highwater_=snapshot.generation;
            if(!snapshot.ok||snapshot.fallback||snapshot.error!=app_settings::SettingsStatus::Ok||
               app_settings::validate_settings(snapshot.settings)!=app_settings::SettingsStatus::Ok||
               after>=deadline)return {};
            // All configured consumers receive the same snapshot and absolute deadline.
            // Disabled is a legitimate feature-specific result, not a fault.
            const auto agent=agent_.publish_shared(snapshot,deadline);
            const auto voice=voice_.settings_.publish_shared(snapshot,deadline);
            const auto association=association_?association_->publish_shared(snapshot,deadline):
                ai::WorkerReloadStatus::Disabled;
            const auto final=clock_.now_ms();
            if((agent!=ar::AgentSettingsStatus::Applied&&agent!=ar::AgentSettingsStatus::Disabled)||
               (voice!=vs::VoiceStatus::Ok&&voice!=vs::VoiceStatus::FeatureDisabled)||
               (association!=ai::WorkerReloadStatus::Applied&&association!=ai::WorkerReloadStatus::Disabled)||
               !final||final>=deadline){
                revoke_locked();
                return {0,!final?ar::AgentSettingsStatus::ClockFault:ar::AgentSettingsStatus::Rejected,
                          !final?vs::VoiceStatus::ClockRollback:vs::VoiceStatus::InvalidInput,
                          ai::WorkerReloadStatus::RuntimeRejected};
            }
            deadline_=deadline;generation_=snapshot.generation;
            wake_.notify_one();
            return {generation_,agent,voice,association};
        }catch(...){revoke_locked();return {};}
    }

    bool revoke(){std::lock_guard<std::mutex> lock(mutex_);return revoke_locked();}
    // Manual fixture tick remains supported.
    void sweep(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();}
    std::uint64_t generation(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return generation_;}
    bool agent_enabled(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return agent_.settings_current();}
    bool voice_enabled(vs::SessionKind kind){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.is_enabled(kind);}
    bool association_enabled(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return generation_&&worker_&&worker_->current_view().enabled;}
    pa::FocusDecision observe_association(const pa::FocusObservation& sample){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return association_?association_->observe(sample):pa::FocusDecision::Denied;
    }
    bool submit_association(std::string_view pinyin,std::uint64_t ttl_ms){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return association_&&association_->submit(pinyin,ttl_ms);
    }
    std::optional<pa::HostSelectionLease::DisplayTicket> poll_association(
        std::vector<std::string>& candidates,std::uint64_t* deadline=nullptr){
        std::lock_guard<std::mutex> lock(mutex_);
        if(deadline)*deadline=0;
        pa::detail::wipe_candidates(candidates);
        sweep_locked();return association_?association_->poll(candidates,deadline):std::nullopt;
    }
    std::optional<pa::HostSelectionLease::Ticket> select_association(
        const pa::HostSelectionLease::DisplayTicket& display,std::size_t slot,bool explicit_gesture){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return association_?association_->select(display,slot,explicit_gesture):std::nullopt;
    }
    bool consume_association(const pa::HostSelectionLease::Ticket& selection,std::string& text){
        std::lock_guard<std::mutex> lock(mutex_);
        ph::wipe_string(text);
        sweep_locked();return association_&&association_->consume(selection,text);
    }
    void invalidate_association(std::uint64_t sequence){
        std::lock_guard<std::mutex> lock(mutex_);
        if(association_)association_->invalidate(sequence);
    }

    ar::PlannerTicket submit_agent(const ar::AgentHostObservation& observation,
                                  const std::string& instruction,const std::string& selection){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return agent_.submit_command(observation,instruction,selection);
    }
    ar::PlannerPollResult poll_agent(ar::PlannerTicket ticket,const ar::AgentHostObservation& observation){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return agent_.poll(ticket,observation);
    }
    ar::CandidateAuthorization confirm_agent(const ar::AgentHostObservation& observation,
                                   ar::PlannerTicket ticket,const ar::ac::DisplayPlan& shown){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return agent_.confirm(observation,ticket,shown);
    }
    void invalidate_agent(std::uint64_t sequence){std::lock_guard<std::mutex> lock(mutex_);agent_.invalidate(sequence);}
    bool cancel_agent(ar::PlannerTicket ticket){std::lock_guard<std::mutex> lock(mutex_);return agent_.cancel(ticket);}
    bool planner_idle(){std::lock_guard<std::mutex> lock(mutex_);return agent_.planner_idle();}

    vs::VoiceStatus configure_voice(const vs::SessionConfig& config){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.configure(config);}
    vs::VoiceStatus update_voice_context(const vs::HostContext& context){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.update_host_context(context);}
    vs::VoiceStatus confirm_voice(vs::SessionKind kind,vs::SessionConfirmation& out){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return voice_.request_confirmation(kind,out);
    }
    vc::CaptureStatus start_asr(const vs::SessionConfirmation& c,const std::string& model,
                                std::shared_ptr<vp::IOfflineAudioExchange> exchange,bool permission=false){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return voice_.start_asr(c,model,std::move(exchange),permission);
    }
    vc::CaptureStatus capture_asr_once(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.capture_asr_once();}
    vp::BatchStatus finish_asr(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.finish_asr();}
    std::optional<vp::AsrCompletion> poll_asr(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.poll_asr();}
    bool can_display_asr(const vs::VirtualCandidate& c){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.can_display_asr(c);}
    bool select_asr(const vs::VirtualCandidate& c,std::string& text){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.select_asr(c,text);}
    bool retire_asr(){std::lock_guard<std::mutex> lock(mutex_);return voice_.retire_asr();}

    lr::LiveStatus start_live(const vs::SessionConfirmation& c,const std::string& model,
                              std::unique_ptr<lr::IOfflineLiveTransport> transport,
                              std::unique_ptr<lr::IOfflinePlaybackSink> sink,bool permission=false){
        std::lock_guard<std::mutex> lock(mutex_);
        sweep_locked();return voice_.start_live(c,model,std::move(transport),std::move(sink),permission);
    }
    vc::CaptureStatus begin_live_capture(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.begin_live_capture();}
    vc::CaptureStatus capture_live_once(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.capture_live_once();}
    lr::LiveStatus finish_live_capture(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.finish_live_capture();}
    lr::LiveStatus receive_live_once(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.receive_live_once();}
    lr::PlaybackProgress tick_live(){std::lock_guard<std::mutex> lock(mutex_);sweep_locked();return voice_.tick_live();}
    void close_live(){std::lock_guard<std::mutex> lock(mutex_);voice_.close_live();}

private:

    bool revoke_locked(){
        generation_=deadline_=0;
        bool clean=true;
        // Independent attempts: one cleanup failure must not skip the rest.
        try{if(association_&&!association_->revoke_shared())clean=false;}catch(...){clean=false;}
        try{agent_.revoke();}catch(...){clean=false;}
        try{voice_.revoke();}catch(...){clean=false;}
        wake_.notify_one();
        return clean;
    }
    void sweep_locked(){
        const auto now=clock_.now_ms();
        if(!deadline_||!now||now>=deadline_){
            if(!revoke_locked())timer_fault_=true;
            return;
        }
        voice_.sweep();
    }
    // Synthetic-only opt-in: while callers are idle, clean up every lane
    // without another host poll. A running synchronous synthetic device or
    // Live operation is serialized, not forcibly interrupted by this timer.
    void idle_loop(){
        std::unique_lock<std::mutex> lock(mutex_);
        while(!stop_){
            wake_.wait(lock,[this]{return stop_||deadline_||voice_.asr_retired_;});
            if(stop_||wake_.wait_for(lock,std::chrono::milliseconds(25),[this]{return stop_;}))break;
            try{
                if(deadline_)sweep_locked();
                else voice_.sweep(); // drain retired ASR without sampling the clock
            }catch(...){
                timer_fault_=true;
                revoke_locked();
                break;
            }
        }
    }
    SharedClock clock_;
    app_settings::AppSettingsStore& store_;
    NoCredentials credentials_;
    std::optional<settings_control::ControlSession> control_;
    const bool enabled_;
    std::uint64_t highwater_=0,generation_=0,deadline_=0;
    ar::SettingsBoundOfflineAgent agent_;
    vp::OfflineVoiceHost voice_;
    // Host/queue/timer join before the private Worker, and clock outlives all.
    std::unique_ptr<ai::ProviderWorkerSession> worker_;
    std::unique_ptr<pa::TimedAssociationHost> association_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_=false,timer_fault_=false;
    std::thread timer_;
};

} // namespace hagemi::ai_backend
