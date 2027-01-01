#pragma once
#include "async_asr_owner.hpp"
#include "voice_capture/pcm_capture_lease.hpp"

namespace hagemi::voice_provider {
namespace vc=hagemi::voice_capture;

// One explicit offline ASR utterance. The trusted backend thread owns
// all calls and destruction. This composes the existing capture lease,
// model and joined batch owner; it does not add a physical device, live
// provider, or user-input collector. The borrowed dependencies outlive it.
// No calls from a key/UI thread: capture open/read/close may wait.
class OfflineAsrCaptureDriver final {
public:
    OfflineAsrCaptureDriver(vs::VoiceSessionModel& model,vc::ICaptureDevice& device,
                            vc::CaptureArbiter& arbiter,
                            std::shared_ptr<IOfflineAudioExchange> exchange={},
                            bool isolated_fixture_enabled=false)
        :model_(model),device_(device),arbiter_(arbiter),
         owner_(model,isolated_fixture_enabled?std::move(exchange):nullptr),
         fixture_enabled_(isolated_fixture_enabled){}
    OfflineAsrCaptureDriver(const OfflineAsrCaptureDriver&)=delete;
    OfflineAsrCaptureDriver& operator=(const OfflineAsrCaptureDriver&)=delete;
    ~OfflineAsrCaptureDriver(){cancel();}

    vc::CaptureStatus start(const vs::SessionConfirmation& confirmation,
                            const std::string& trusted_model,
                            bool explicit_device_permission=false){
        if(state_!=State::Idle)return vc::CaptureStatus::Denied;
        state_=State::Terminal; // one-shot, including failed admission
        if(!fixture_enabled_||!explicit_device_permission)return vc::CaptureStatus::Denied;
        try {
            if(owner_.start(confirmation,trusted_model,handle_)!=BatchStatus::Ok)
                return vc::CaptureStatus::Denied;
            lease_=std::make_unique<vc::PcmCaptureLease>(model_,handle_,device_,arbiter_,true);
            const auto status=lease_->start();
            if(status!=vc::CaptureStatus::Ready){cancel();return status;}
            state_=State::Capturing;
            return status;
        } catch (...) {cancel();return vc::CaptureStatus::Fault;}
    }

    // One bounded capture read on the owner thread. No model exchange here.
    // Only real frame reads advance sequence; timeouts carry no audio.
    vc::CaptureStatus pump(){
        if(state_==State::CaptureEnded)return vc::CaptureStatus::Exhausted;
        if(state_!=State::Capturing||!lease_)return vc::CaptureStatus::Denied;
        vc::PcmFrame frame;
        const auto status=lease_->next(frame);
        if(status==vc::CaptureStatus::Timeout)return status;
        if(status==vc::CaptureStatus::Exhausted){state_=State::CaptureEnded;return status;}
        if(status!=vc::CaptureStatus::Frame){cancel();return status;}
        try {
            std::vector<std::uint8_t> bytes;
            struct Wipe {std::vector<std::uint8_t>& value;~Wipe(){wipe_pcm(value);}} wipe{bytes};
            bytes.assign(frame.data(),frame.data()+frame.size());
            const vs::SyntheticAudioFrame metadata{vs::AudioEncoding::Pcm16Le,16000,1,16,bytes.size()};
            const auto result=owner_.append(handle_,++sequence_,metadata,bytes);
            if(result==BatchStatus::Ok)return vc::CaptureStatus::Frame;
            cancel();
            return result==BatchStatus::Stale||result==BatchStatus::Cancelled?
                vc::CaptureStatus::Cancelled:vc::CaptureStatus::Fault;
        } catch (...) {cancel();return vc::CaptureStatus::Fault;}
    }

    // Explicit utterance-end gesture delivered by the trusted host. Device
    // and arbiter are closed/released before scheduling the one exchange.
    // Natural capture exhaustion never submits a request autonomously.
    BatchStatus finish(){
        if(state_!=State::Capturing&&state_!=State::CaptureEnded)return BatchStatus::Stale;
        if(!sequence_){cancel();return BatchStatus::Empty;}
        try {
            lease_->finish_capture();
            if(!model_.session_is_current(handle_)){cancel();return BatchStatus::Stale;}
            const auto status=owner_.request_finish(handle_,1);
            if(status!=BatchStatus::Ok){cancel();return status;}
            state_=State::Waiting;
            return BatchStatus::Ok;
        } catch (...) {cancel();return BatchStatus::WireRejected;}
    }
    std::optional<AsrCompletion> poll(){
        if(state_!=State::Waiting)return {};
        auto result=owner_.poll(handle_);
        if(result)state_=result->status==BatchStatus::Ok?State::Delivered:State::Terminal;
        return result;
    }
    bool can_display(const vs::VirtualCandidate& candidate){
        return state_==State::Delivered&&owner_.can_display(handle_,candidate);
    }
    bool select(const vs::VirtualCandidate& candidate,std::string& text){
        ph::wipe_string(text);
        if(state_!=State::Delivered||!owner_.select(handle_,candidate,text))return false;
        state_=State::Terminal;return true;
    }
    // Explicit backend idle sweep; settings/focus invalidation cannot wait
    // for the next audio frame or a late provider completion.
    bool expire_if_stale(){
        if(!handle_.instance_id||state_==State::Terminal)return state_==State::Terminal;
        if(model_.session_is_current(handle_))return false;
        cancel();return true;
    }
    // A cancelled synthetic exchange can still be physically draining.
    bool draining(){return owner_.draining();}

    // All calls are serialized by the owner thread. Independent model focus/
    // permission invalidation can occur during a read and is rechecked by
    // PcmCaptureLease and AsrBatchSession; capture reads are bounded.
    void cancel() noexcept{
        state_=State::Terminal;
        try{if(handle_.instance_id)owner_.cancel(handle_);}catch(...){}
        lease_.reset(); // closes any active or partial capture on owner thread
        handle_={};
    }
private:
    enum class State{Idle,Capturing,CaptureEnded,Waiting,Delivered,Terminal};
    vs::VoiceSessionModel& model_;
    vc::ICaptureDevice& device_;
    vc::CaptureArbiter& arbiter_;
    AsyncAsrOwner owner_;
    const bool fixture_enabled_;
    std::unique_ptr<vc::PcmCaptureLease> lease_;
    vs::SessionHandle handle_;
    std::uint64_t sequence_=0;
    State state_=State::Idle;
};
} // namespace hagemi::voice_provider
