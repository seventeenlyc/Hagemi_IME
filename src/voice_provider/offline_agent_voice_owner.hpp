#pragma once

#include "agent_runtime/settings_bound_offline_agent.hpp"
#include "offline_voice_host.hpp"
#include "ipc/product_association/timed_association_host.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <stdexcept>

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
// All public calls are serialized by the trusted backend owner; never use
// from a key/UI callback. The borrowed clock, store and synthetic device
// outlive the owner. Optional association uses only the isolated synthetic
// transport and in-memory fixture credentials; no actual network/device.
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
                           std::shared_ptr<ph::IHttpTransport> synthetic_association={})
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
    }
    ~OfflineAgentVoiceOwner(){revoke();}
    OfflineAgentVoiceOwner(const ar::ac::IClock&&,app_settings::AppSettingsStore&,vc::ICaptureDevice&,
                           ar::AsyncLocalAgent::Exchange={},bool=false,
                           std::shared_ptr<ph::IHttpTransport> ={})=delete;
    OfflineAgentVoiceOwner(const OfflineAgentVoiceOwner&)=delete;
    OfflineAgentVoiceOwner& operator=(const OfflineAgentVoiceOwner&)=delete;

    ReloadResult reload(std::uint64_t ttl_ms){
        if(!revoke())return {};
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
                revoke();
                return {0,!final?ar::AgentSettingsStatus::ClockFault:ar::AgentSettingsStatus::Rejected,
                          !final?vs::VoiceStatus::ClockRollback:vs::VoiceStatus::InvalidInput,
                          ai::WorkerReloadStatus::RuntimeRejected};
            }
            deadline_=deadline;generation_=snapshot.generation;
            return {generation_,agent,voice,association};
        }catch(...){revoke();return {};}
    }

    bool revoke(){
        generation_=deadline_=0;
        // Retire the new association lane before any potentially slow voice
        // cleanup; no late queue result may survive the transaction.
        const bool clean=!association_||association_->revoke_shared();
        agent_.revoke();
        voice_.revoke();
        return clean;
    }
    // Schedule even with no input/audio; never performs playback. The Agent
    // also has its own independent expiry timer for a blocked planner.
    void sweep(){
        const auto now=clock_.now_ms();
        if(!deadline_||!now||now>=deadline_){revoke();return;}
        voice_.sweep();
    }
    std::uint64_t generation(){sweep();return generation_;}
    bool agent_enabled(){sweep();return agent_.settings_current();}
    bool voice_enabled(vs::SessionKind kind){sweep();return voice_.is_enabled(kind);}
    bool association_enabled(){sweep();return generation_&&worker_&&worker_->current_view().enabled;}
    pa::FocusDecision observe_association(const pa::FocusObservation& sample){
        sweep();return association_?association_->observe(sample):pa::FocusDecision::Denied;
    }
    bool submit_association(std::string_view pinyin,std::uint64_t ttl_ms){
        sweep();return association_&&association_->submit(pinyin,ttl_ms);
    }
    std::optional<pa::HostSelectionLease::DisplayTicket> poll_association(
        std::vector<std::string>& candidates,std::uint64_t* deadline=nullptr){
        if(deadline)*deadline=0;
        pa::detail::wipe_candidates(candidates);
        sweep();return association_?association_->poll(candidates,deadline):std::nullopt;
    }
    std::optional<pa::HostSelectionLease::Ticket> select_association(
        const pa::HostSelectionLease::DisplayTicket& display,std::size_t slot,bool explicit_gesture){
        sweep();return association_?association_->select(display,slot,explicit_gesture):std::nullopt;
    }
    bool consume_association(const pa::HostSelectionLease::Ticket& selection,std::string& text){
        ph::wipe_string(text);
        sweep();return association_&&association_->consume(selection,text);
    }
    void invalidate_association(std::uint64_t sequence){
        if(association_)association_->invalidate(sequence);
    }

    ar::PlannerTicket submit_agent(const ar::AgentHostObservation& observation,
                                  const std::string& instruction,const std::string& selection){
        sweep();return agent_.submit_command(observation,instruction,selection);
    }
    ar::PlannerPollResult poll_agent(ar::PlannerTicket ticket,const ar::AgentHostObservation& observation){
        sweep();return agent_.poll(ticket,observation);
    }
    ar::CandidateAuthorization confirm_agent(const ar::AgentHostObservation& observation,
                                   ar::PlannerTicket ticket,const ar::ac::DisplayPlan& shown){
        sweep();return agent_.confirm(observation,ticket,shown);
    }
    void invalidate_agent(std::uint64_t sequence){agent_.invalidate(sequence);}
    bool cancel_agent(ar::PlannerTicket ticket){return agent_.cancel(ticket);}
    bool planner_idle(){return agent_.planner_idle();}

    vs::VoiceStatus configure_voice(const vs::SessionConfig& config){sweep();return voice_.configure(config);}
    vs::VoiceStatus update_voice_context(const vs::HostContext& context){sweep();return voice_.update_host_context(context);}
    vs::VoiceStatus confirm_voice(vs::SessionKind kind,vs::SessionConfirmation& out){
        sweep();return voice_.request_confirmation(kind,out);
    }
    vc::CaptureStatus start_asr(const vs::SessionConfirmation& c,const std::string& model,
                                std::shared_ptr<vp::IOfflineAudioExchange> exchange,bool permission=false){
        sweep();return voice_.start_asr(c,model,std::move(exchange),permission);
    }
    vc::CaptureStatus capture_asr_once(){sweep();return voice_.capture_asr_once();}
    vp::BatchStatus finish_asr(){sweep();return voice_.finish_asr();}
    std::optional<vp::AsrCompletion> poll_asr(){sweep();return voice_.poll_asr();}
    bool can_display_asr(const vs::VirtualCandidate& c){sweep();return voice_.can_display_asr(c);}
    bool select_asr(const vs::VirtualCandidate& c,std::string& text){sweep();return voice_.select_asr(c,text);}
    bool retire_asr(){return voice_.retire_asr();}

    lr::LiveStatus start_live(const vs::SessionConfirmation& c,const std::string& model,
                              std::unique_ptr<lr::IOfflineLiveTransport> transport,
                              std::unique_ptr<lr::IOfflinePlaybackSink> sink,bool permission=false){
        sweep();return voice_.start_live(c,model,std::move(transport),std::move(sink),permission);
    }
    vc::CaptureStatus begin_live_capture(){sweep();return voice_.begin_live_capture();}
    vc::CaptureStatus capture_live_once(){sweep();return voice_.capture_live_once();}
    lr::LiveStatus finish_live_capture(){sweep();return voice_.finish_live_capture();}
    lr::LiveStatus receive_live_once(){sweep();return voice_.receive_live_once();}
    lr::PlaybackProgress tick_live(){sweep();return voice_.tick_live();}
    void close_live(){voice_.close_live();}

private:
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
};

} // namespace hagemi::ai_backend
