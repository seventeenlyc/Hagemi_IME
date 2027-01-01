#pragma once

#include "offline_asr_capture_driver.hpp"
#include "live_runtime/offline_live_host.hpp"
#include "voice_runtime/offline_voice_settings_source.hpp"
#include <memory>
#include <utility>

namespace hagemi::voice_provider {

// Explicit trusted OFFLINE owner integrating both real offline adapters with
// one settings authority, checked clock and shared capture arbiter. All host
// calls/destruction run on one serialized backend thread, never a key/UI
// callback. The injected isolated store, clock and device outlive this host.
// No real provider, system path discovery, credential or hardware is supplied.
class OfflineVoiceHost final {
    using Status=vs::VoiceStatus;
public:
    OfflineVoiceHost(const vs::IClock& clock,app_settings::AppSettingsStore& store,
                     vc::ICaptureDevice& device,bool isolated_fixture_enabled=false)
        :settings_(clock,store),device_(device),enabled_(isolated_fixture_enabled){}
    OfflineVoiceHost(const vs::IClock&&,app_settings::AppSettingsStore&,
                     vc::ICaptureDevice&,bool=false)=delete;
    OfflineVoiceHost(const OfflineVoiceHost&)=delete;
    OfflineVoiceHost& operator=(const OfflineVoiceHost&)=delete;

    Status configure(const vs::SessionConfig& config){
        const auto result=settings_.model().configure(config);
        sweep();return result;
    }
    Status update_host_context(const vs::HostContext& context){
        const auto result=settings_.model().update_host_context(context);
        sweep();return result;
    }
    Status request_confirmation(vs::SessionKind kind,vs::SessionConfirmation& out){
        out={};
        if(!enabled_)return Status::FeatureDisabled;
        sweep();
        return settings_.model().request_confirmation(kind,out);
    }
    bool is_enabled(vs::SessionKind kind)const{
        return enabled_&&settings_.model().is_enabled(kind);
    }

    // Revoke both old channels before cleanup or disk I/O. Physical ASR
    // cancellation is cooperative: retain the old worker while it drains;
    // never create a second physical ASR exchange as a shortcut.
    Status reload(std::uint64_t ttl_ms){
        revoke();
        if(!enabled_)return Status::FeatureDisabled;
        return settings_.reload(ttl_ms);
    }
    void revoke(){
        settings_.revoke();
        (void)retire_asr();
        close_live();
    }

    vc::CaptureStatus start_asr(const vs::SessionConfirmation& confirmation,
                                const std::string& model,
                                std::shared_ptr<IOfflineAudioExchange> exchange,
                                bool explicit_device_permission=false){
        sweep();
        if(!enabled_||!explicit_device_permission||!exchange||asr_)return vc::CaptureStatus::Denied;
        try{
            asr_=std::make_unique<OfflineAsrCaptureDriver>(
                settings_.model(),device_,arbiter_,std::move(exchange),true);
            const auto result=asr_->start(confirmation,model,true);
            if(result!=vc::CaptureStatus::Ready)(void)retire_asr();
            return result;
        }catch(...){(void)retire_asr();return vc::CaptureStatus::Fault;}
    }
    vc::CaptureStatus capture_asr_once(){
        return asr_&&!asr_retired_?asr_->pump():vc::CaptureStatus::Denied;
    }
    BatchStatus finish_asr(){
        return asr_&&!asr_retired_?asr_->finish():BatchStatus::Stale;
    }
    std::optional<AsrCompletion> poll_asr(){
        if(!asr_||asr_retired_)return {};
        return asr_->poll();
    }
    bool can_display_asr(const vs::VirtualCandidate& c){
        return asr_&&!asr_retired_&&asr_->can_display(c);
    }
    bool select_asr(const vs::VirtualCandidate& c,std::string& text){
        ph::wipe_string(text);
        if(!asr_||asr_retired_||!asr_->select(c,text))return false;
        (void)retire_asr();return true;
    }
    // Explicit quit, or cleanup after a terminal result. A false return
    // means a cancelled exchange still owns its joined worker.
    bool retire_asr(){
        if(!asr_)return true;
        if(!asr_retired_){asr_retired_=true;asr_->cancel();}
        if(asr_->draining())return false;
        asr_.reset();asr_retired_=false;return true;
    }

    live_runtime::LiveStatus start_live(const vs::SessionConfirmation& confirmation,
                      const std::string& model,
                      std::unique_ptr<live_runtime::IOfflineLiveTransport> transport,
                      std::unique_ptr<live_runtime::IOfflinePlaybackSink> sink,
                      bool explicit_device_permission=false){
        sweep();
        if(!enabled_||!explicit_device_permission||!transport||!sink||live_)
            return live_runtime::LiveStatus::Disabled;
        try{
            live_=std::make_unique<live_runtime::OfflineLiveHost>(
                settings_.model(),settings_.clock(),device_,arbiter_,
                std::move(transport),std::move(sink),true);
            const auto result=live_->start(confirmation,model,true);
            if(result!=live_runtime::LiveStatus::Ok)close_live();
            return result;
        }catch(...){close_live();return live_runtime::LiveStatus::Rejected;}
    }
    vc::CaptureStatus begin_live_capture(){
        return live_?live_->begin_capture():vc::CaptureStatus::Denied;
    }
    vc::CaptureStatus capture_live_once(){
        return live_?live_->capture_once():vc::CaptureStatus::Denied;
    }
    live_runtime::LiveStatus finish_live_capture(){
        return live_?live_->finish_capture():live_runtime::LiveStatus::Stale;
    }
    live_runtime::LiveStatus receive_live_once(){
        return live_?live_->receive_once():live_runtime::LiveStatus::Closed;
    }
    live_runtime::PlaybackProgress tick_live(){
        if(!live_)return live_runtime::PlaybackProgress::Closed;
        const auto result=live_->tick();
        if(result==live_runtime::PlaybackProgress::Closed||result==live_runtime::PlaybackProgress::Fault)
            close_live();
        return result;
    }
    void close_live(){if(live_){live_->close();live_.reset();}}

    // Backend owner schedules this even when there is no input/audio.
    void sweep(){
        if(asr_&&(asr_retired_||asr_->expire_if_stale()))(void)retire_asr();
        if(live_&&live_->expire_if_stale())close_live();
    }

private:
    friend class hagemi::ai_backend::OfflineAgentVoiceOwner;
    // Declaration order ensures joined workers and Live die before model.
    voice_runtime::OfflineVoiceSettingsSource settings_;
    vc::ICaptureDevice& device_;
    vc::CaptureArbiter arbiter_;
    const bool enabled_;
    bool asr_retired_=false;
    std::unique_ptr<OfflineAsrCaptureDriver> asr_;
    std::unique_ptr<live_runtime::OfflineLiveHost> live_;
};

} // namespace hagemi::voice_provider
