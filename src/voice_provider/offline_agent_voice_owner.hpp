#pragma once

#include "agent_runtime/settings_bound_offline_agent.hpp"
#include "offline_voice_host.hpp"

namespace hagemi::ai_backend {

namespace ar=agent_runtime;
namespace vp=voice_provider;
namespace vs=voice_session;
namespace vc=voice_capture;
namespace lr=live_runtime;

// One backend-owned, read-only, explicitly opted-in offline Agent/voice
// generation. These hosts are private: no independent reload or mutable
// settings publication can bypass the common revoke-before-read transaction.
// All public calls are serialized by the trusted backend owner; never use
// from a key/UI callback. The borrowed clock, store and synthetic device
// outlive the owner. No association Worker or real network/device is wired.
class OfflineAgentVoiceOwner final {
    class SharedClock final:public ar::ac::IClock,public vs::IClock {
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
    };
    OfflineAgentVoiceOwner(const ar::ac::IClock& clock,app_settings::AppSettingsStore& store,
                           vc::ICaptureDevice& device,ar::AsyncLocalAgent::Exchange synthetic={},
                           bool isolated_fixture_enabled=false)
        :clock_(clock),store_(store),enabled_(isolated_fixture_enabled),
         agent_(clock_,store,std::move(synthetic),enabled_,ar::AgentExpiryMode::IndependentBackendTimer),
         voice_(clock_,store,device,enabled_){}
    ~OfflineAgentVoiceOwner(){revoke();}
    OfflineAgentVoiceOwner(const ar::ac::IClock&&,app_settings::AppSettingsStore&,vc::ICaptureDevice&,
                           ar::AsyncLocalAgent::Exchange={},bool=false)=delete;
    OfflineAgentVoiceOwner(const OfflineAgentVoiceOwner&)=delete;
    OfflineAgentVoiceOwner& operator=(const OfflineAgentVoiceOwner&)=delete;

    ReloadResult reload(std::uint64_t ttl_ms){
        revoke();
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
            // Both consumers receive the same snapshot and absolute deadline.
            // Disabled is a legitimate feature-specific result, not a fault.
            const auto agent=agent_.publish_shared(snapshot,deadline);
            const auto voice=voice_.settings_.publish_shared(snapshot,deadline);
            const auto final=clock_.now_ms();
            if((agent!=ar::AgentSettingsStatus::Applied&&agent!=ar::AgentSettingsStatus::Disabled)||
               (voice!=vs::VoiceStatus::Ok&&voice!=vs::VoiceStatus::FeatureDisabled)||
               !final||final>=deadline){
                revoke();
                return {0,!final?ar::AgentSettingsStatus::ClockFault:ar::AgentSettingsStatus::Rejected,
                          !final?vs::VoiceStatus::ClockRollback:vs::VoiceStatus::InvalidInput};
            }
            deadline_=deadline;generation_=snapshot.generation;
            return {generation_,agent,voice};
        }catch(...){revoke();return {};}
    }

    void revoke(){
        generation_=deadline_=0;
        agent_.revoke();
        voice_.revoke();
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
};

} // namespace hagemi::ai_backend
