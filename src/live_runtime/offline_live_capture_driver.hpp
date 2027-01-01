#pragma once
#include "offline_live_session.hpp"
#include "voice_capture/pcm_capture_lease.hpp"
#include <memory>

namespace hagemi::live_runtime {
namespace vc=hagemi::voice_capture;

// One explicitly confirmed, fresh offline Live session, one capture turn.
// The trusted serialized backend owns the session and driver (including
// destruction), and must keep the borrowed dependencies alive. This driver
// never sends wire messages or opens a real device. It hands bounded wire
// messages to the trusted offline fixture; callers must not retain/replay them
// after revocation. No call belongs on a key/UI thread.
class OfflineLiveCaptureDriver final {
public:
    OfflineLiveCaptureDriver(OfflineLiveSession& session,vs::VoiceSessionModel& model,
                             vs::SessionHandle bound,vc::ICaptureDevice& device,
                             vc::CaptureArbiter& arbiter,bool isolated_fixture_enabled=false)
        :session_(session),model_(model),bound_(std::move(bound)),device_(device),
         arbiter_(arbiter),fixture_enabled_(isolated_fixture_enabled){}
    OfflineLiveCaptureDriver(const OfflineLiveCaptureDriver&)=delete;
    OfflineLiveCaptureDriver& operator=(const OfflineLiveCaptureDriver&)=delete;
    ~OfflineLiveCaptureDriver(){cancel();}

    vc::CaptureStatus start(std::string& wire,bool explicit_device_permission=false){
        ph::wipe_string(wire);
        if(state_!=State::Idle)return vc::CaptureStatus::Denied;
        state_=State::Terminal;
        if(!fixture_enabled_||!explicit_device_permission||bound_.kind!=vs::SessionKind::Live)
            return vc::CaptureStatus::Denied;
        try {
            if(!session_.transport_current(bound_)||!model_.session_is_current(bound_)||
               session_.phase()!=LivePhase::Ready||session_.current_generation()!=0)
                return vc::CaptureStatus::Denied;
            lease_=std::make_unique<vc::PcmCaptureLease>(model_,bound_,device_,arbiter_,true);
            const auto status=lease_->start();
            if(status!=vc::CaptureStatus::Ready){lease_.reset();return status;}
            state_=State::Capturing;
            if(session_.begin_turn(bound_,wire)!=LiveStatus::Ok||
               !session_.transport_current(bound_)){
                ph::wipe_string(wire);cancel();return vc::CaptureStatus::Cancelled;
            }
            return vc::CaptureStatus::Ready;
        } catch (...) {ph::wipe_string(wire);cancel();return vc::CaptureStatus::Fault;}
    }

    vc::CaptureStatus pump(std::string& wire){
        ph::wipe_string(wire);
        if(state_==State::CaptureEnded)return vc::CaptureStatus::Exhausted;
        if(state_!=State::Capturing||!lease_)return vc::CaptureStatus::Denied;
        vc::PcmFrame frame;
        const auto status=lease_->next(frame);
        if(status==vc::CaptureStatus::Timeout)return status;
        if(status==vc::CaptureStatus::Exhausted){state_=State::CaptureEnded;return status;}
        if(status!=vc::CaptureStatus::Frame){cancel();return status;}
        try {
            std::vector<std::uint8_t> bytes;
            struct Wipe{std::vector<std::uint8_t>& v;~Wipe(){wipe_audio(v);}} wipe{bytes};
            bytes.assign(frame.data(),frame.data()+frame.size());
            const vs::SyntheticAudioFrame meta{vs::AudioEncoding::Pcm16Le,16000,1,16,bytes.size()};
            const auto result=session_.audio_frame(bound_,++sequence_,meta,bytes,wire);
            if(result==LiveStatus::Ok&&session_.transport_current(bound_))return vc::CaptureStatus::Frame;
            ph::wipe_string(wire);cancel();
            return result==LiveStatus::Stale?vc::CaptureStatus::Cancelled:vc::CaptureStatus::Fault;
        } catch (...) {ph::wipe_string(wire);cancel();return vc::CaptureStatus::Fault;}
    }

    // Explicit end only; exhaustion is never a remote activityEnd gesture.
    // Close the physical lease before issuing the local wire message. The
    // successful caller retains the exact session for existing receive/playback.
    LiveStatus finish(std::string& wire){
        ph::wipe_string(wire);
        if(state_!=State::Capturing&&state_!=State::CaptureEnded)return LiveStatus::Stale;
        if(!sequence_){cancel();return LiveStatus::OutOfOrder;}
        try{
            lease_->finish_capture();
            const auto result=session_.end_turn(bound_,wire);
            if(result!=LiveStatus::Ok||!session_.transport_current(bound_)){
                ph::wipe_string(wire);cancel();
                return result==LiveStatus::Ok?LiveStatus::Stale:result;
            }
            lease_.reset();state_=State::Finished;return LiveStatus::Ok;
        }catch(...){ph::wipe_string(wire);cancel();return LiveStatus::Rejected;}
    }

    void cancel()noexcept{
        // Never let destruction of a failed, unopened or already finished
        // driver close a caller's other session or successful receive turn.
        const bool owned=state_==State::Capturing||state_==State::CaptureEnded;
        state_=State::Terminal;
        lease_.reset();
        if(owned){try{(void)session_.transport_closed(bound_);}catch(...){}}
    }
private:
    enum class State{Idle,Capturing,CaptureEnded,Finished,Terminal};
    OfflineLiveSession& session_;
    vs::VoiceSessionModel& model_;
    const vs::SessionHandle bound_;
    vc::ICaptureDevice& device_;
    vc::CaptureArbiter& arbiter_;
    const bool fixture_enabled_;
    std::unique_ptr<vc::PcmCaptureLease> lease_;
    State state_=State::Idle;
    std::uint64_t sequence_=0;
};
} // namespace hagemi::live_runtime
