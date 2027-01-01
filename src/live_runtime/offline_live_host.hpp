#pragma once
#include "offline_live_capture_driver.hpp"
#include "live_receive_framer.hpp"
#include "offline_playback_driver.hpp"
#include <array>

namespace hagemi::live_runtime {

enum class OfflineReceiveProgress { Idle, Frame, Fault };

// One trusted offline socket fixture's bounded receive completion. The
// generation is recorded by the ordered fixture at receipt, NOT parsed from
// provider payload or stamped from whatever turn is current when polled.
struct OfflineReceiveFrame final {
    ReceiveKind kind=ReceiveKind::Fault;
    std::uint64_t observed_generation=0;
    std::array<char,kMaxJsonBytes> bytes{};
    std::size_t size=0;
    OfflineReceiveFrame()=default;
    OfflineReceiveFrame(const OfflineReceiveFrame&)=delete;
    OfflineReceiveFrame& operator=(const OfflineReceiveFrame&)=delete;
    ~OfflineReceiveFrame()noexcept{
        volatile char* p=bytes.data();
        for(std::size_t i=0;i<bytes.size();++i)p[i]=0;
    }
};

// Synthetic only. No network implementation is supplied here. Each host
// owns one unique transport instance for one confirmed socket. Send and poll
// must be bounded, never reenter the host, never retain the borrowed buffers,
// and copy data only for fixture processing. close() must discard pending I/O.
class IOfflineLiveTransport {
public:
    virtual ~IOfflineLiveTransport()=default;
    virtual bool send_text(std::string_view wire,std::uint64_t generation)=0;
    virtual OfflineReceiveProgress poll(OfflineReceiveFrame& frame)=0;
    virtual void close()noexcept=0;
};

// Single-turn backend coordinator; all methods (including destruction) run
// on one trusted serialized owner. No raw outbound wire, frame sequence,
// session handle, playback ticket or provider-selected generation is exposed
// to a UI caller. Both injected transport and sink are offline fixtures.
// Model, clock, device and arbiter must outlive the host. A future real adapter
// requires separate approval, physical cancellation and bounded I/O evidence.
class OfflineLiveHost final {
public:
    OfflineLiveHost(vs::VoiceSessionModel& model,const vs::IClock& clock,
                    vc::ICaptureDevice& device,vc::CaptureArbiter& arbiter,
                    std::unique_ptr<IOfflineLiveTransport> transport={},
                    std::unique_ptr<IOfflinePlaybackSink> sink={},
                    bool isolated_fixture_enabled=false)
        :model_(model),clock_(clock),device_(device),arbiter_(arbiter),
         transport_(std::move(transport)),sink_(std::move(sink)),session_(model,isolated_fixture_enabled),
         enabled_(isolated_fixture_enabled){}
    ~OfflineLiveHost(){close();}
    OfflineLiveHost(const OfflineLiveHost&)=delete;
    OfflineLiveHost& operator=(const OfflineLiveHost&)=delete;

    LiveStatus start(const vs::SessionConfirmation& confirmation,const std::string& trusted_model,
                     bool explicit_device_permission=false){
        if(state_!=State::Idle)return LiveStatus::Busy;
        state_=State::Terminal;
        if(!enabled_||!transport_||!sink_||!explicit_device_permission)return LiveStatus::Disabled;
        Wire wire;
        try {
            const auto result=session_.start(confirmation,trusted_model,bound_,wire.value);
            if(result!=LiveStatus::Ok)return result;
            state_=State::Setup;
            framer_=std::make_unique<LiveReceiveFramer>(session_,bound_,clock_);
            capture_=std::make_unique<OfflineLiveCaptureDriver>(session_,model_,bound_,device_,arbiter_,true);
            playback_=std::make_unique<OfflinePlaybackDriver>(session_,bound_,std::move(sink_));
            if(!send(wire.value)){close();return LiveStatus::Closed;}
            return LiveStatus::Ok;
        }catch(...){close();return LiveStatus::Rejected;}
    }

    // Explicit start gesture after setup. Polling can never start capture.
    vc::CaptureStatus begin_capture(){
        if(state_!=State::Setup||!capture_)return vc::CaptureStatus::Denied;
        Wire wire;
        try {
            if(!current()){close();return vc::CaptureStatus::Cancelled;}
            if(session_.phase()!=LivePhase::Ready)return vc::CaptureStatus::Denied;
            const auto result=capture_->start(wire.value,true);
            if(result!=vc::CaptureStatus::Ready){close();return result;}
            state_=State::Capturing;
            if(!send(wire.value)){close();return vc::CaptureStatus::Cancelled;}
            return result;
        }catch(...){close();return vc::CaptureStatus::Fault;}
    }

    vc::CaptureStatus capture_once(){
        if(state_!=State::Capturing&&state_!=State::Exhausted)return vc::CaptureStatus::Denied;
        Wire wire;
        try {
            if(!current()){close();return vc::CaptureStatus::Cancelled;}
            if(state_==State::Exhausted)return vc::CaptureStatus::Exhausted;
            const auto result=capture_->pump(wire.value);
            if(result==vc::CaptureStatus::Frame){
                if(!send(wire.value)){close();return vc::CaptureStatus::Cancelled;}
            }else if(result==vc::CaptureStatus::Exhausted)state_=State::Exhausted;
            else if(result!=vc::CaptureStatus::Timeout){close();return result;}
            if(!current()){close();return vc::CaptureStatus::Cancelled;}
            return result;
        }catch(...){close();return vc::CaptureStatus::Fault;}
    }

    LiveStatus finish_capture(){
        if(state_!=State::Capturing&&state_!=State::Exhausted)return LiveStatus::Stale;
        Wire wire;
        try {
            if(!current()){close();return LiveStatus::Stale;}
            const auto result=capture_->finish(wire.value);
            if(result!=LiveStatus::Ok){close();return result;}
            state_=State::Receiving;
            if(!send(wire.value)){close();return LiveStatus::Closed;}
            return LiveStatus::Ok;
        }catch(...){close();return LiveStatus::Rejected;}
    }

    // Poll at most one bounded receive completion, never allow a raw caller
    // payload or stamp. On interruption immediately invalidate/abort the
    // outstanding sink ticket. Idle tick must also be called without traffic.
    LiveStatus receive_once(){
        try {
            if(!current()){close();return LiveStatus::Closed;}
            OfflineReceiveFrame frame;
            const auto progress=transport_->poll(frame);
            if(!current()){close();return LiveStatus::Closed;}
            if(progress==OfflineReceiveProgress::Idle)return LiveStatus::Ok;
            if(progress!=OfflineReceiveProgress::Frame||frame.size>frame.bytes.size()){
                close();return LiveStatus::Rejected;
            }
            const auto result=framer_->receive(frame.kind,frame.observed_generation,
                                               {frame.bytes.data(),frame.size});
            if(result==LiveStatus::Interrupted){
                if(playback_->tick()==PlaybackProgress::Fault){close();return LiveStatus::Rejected;}
            }
            if(!current()){close();return result==LiveStatus::Ok?LiveStatus::Closed:result;}
            return result;
        }catch(...){close();return LiveStatus::Rejected;}
    }

    // Authorization-only sweep: no sink begin/poll on unrelated host calls.
    bool expire_if_stale(){
        try{if(current())return false;}catch(...){}
        close();return true;
    }

    PlaybackProgress tick(){
        try{
            if(!current()){close();return PlaybackProgress::Closed;}
            const auto result=playback_->tick();
            if(result==PlaybackProgress::Fault||result==PlaybackProgress::Closed||!current()){
                close();return result==PlaybackProgress::Fault?result:PlaybackProgress::Closed;
            }
            return result;
        }catch(...){close();return PlaybackProgress::Fault;}
    }

    void close()noexcept{
        const bool started=state_!=State::Idle&&state_!=State::Terminal;
        state_=State::Terminal;
        if(!started)return;
        try{(void)session_.transport_closed(bound_);}catch(...){}
        capture_.reset(); // device close/release (also on idle timer expiry)
        playback_.reset(); // abort pending sink before transport destruction
        framer_.reset(); // discard partial receive
        if(transport_touched_)transport_->close();
    }

private:
    enum class State { Idle,Setup,Capturing,Exhausted,Receiving,Terminal };
    struct Wire{std::string value;~Wire(){ph::wipe_string(value);}};
    bool current(){
        return state_!=State::Idle&&state_!=State::Terminal&&framer_&&
            framer_->tick()==LiveStatus::Ok;
    }
    bool send(const std::string& wire){
        if(wire.empty()||wire.size()>kMaxJsonBytes||!current())return false;
        const auto generation=session_.current_generation();
        if(!current())return false;
        transport_touched_=true;
        if(!transport_->send_text(wire,generation))return false;
        return current();
    }
    vs::VoiceSessionModel& model_;
    const vs::IClock& clock_;
    vc::ICaptureDevice& device_;
    vc::CaptureArbiter& arbiter_;
    std::unique_ptr<IOfflineLiveTransport> transport_;
    std::unique_ptr<IOfflinePlaybackSink> sink_;
    OfflineLiveSession session_;
    const bool enabled_;
    vs::SessionHandle bound_;
    std::unique_ptr<LiveReceiveFramer> framer_;
    std::unique_ptr<OfflineLiveCaptureDriver> capture_;
    std::unique_ptr<OfflinePlaybackDriver> playback_;
    State state_=State::Idle;
    bool transport_touched_=false;
};
} // namespace hagemi::live_runtime
