#pragma once
#include "gemini_live_wire.hpp"
#include "voice_session/voice_session_model.hpp"
#include <deque>
#include <limits>
#include <mutex>
#include <optional>

namespace hagemi::live_runtime {
inline constexpr std::size_t kMaxPlaybackQueueBytes=48000U; // one second, incl outstanding
inline constexpr std::size_t kMaxPlaybackSessionBytes=480000U; // ten seconds total test ceiling
inline constexpr std::size_t kMaxPlaybackChunks=64;
enum class LiveStatus { Ok, Disabled, Busy, Stale, OutOfOrder, InvalidFrame, Rejected, OverBudget, Interrupted, Closed };
enum class LivePhase { Closed, AwaitSetup, Ready, Sending, Receiving, InterruptedAwaitEnd };

struct PlaybackTicket {
    vs::SessionHandle session;
    std::uint64_t turn_generation=0, sequence=0;
    std::vector<std::uint8_t> pcm24k;
};

inline bool same_session(const vs::SessionHandle& a,const vs::SessionHandle& b) noexcept {
    return a.instance_id&&a.instance_id==b.instance_id&&a.kind==b.kind&&
        a.session_seq==b.session_seq&&a.session_label==b.session_label;
}
inline bool same_ticket(const PlaybackTicket& a,const PlaybackTicket& b) noexcept {
    return same_session(a.session,b.session)&&a.turn_generation==b.turn_generation&&
        a.sequence==b.sequence&&a.pcm24k==b.pcm24k;
}

// A transport-neutral *offline fixture* session controller. It produces and
// consumes actual documented wire messages but has no socket/sound device.
// Outbound messages return only to the trusted fixture driver. The transport
// must never be installed in production until independently approved.
class OfflineLiveSession {
public:
    explicit OfflineLiveSession(vs::VoiceSessionModel& model,bool isolated_fixture_enabled=false)
        :model_(model),fixture_enabled_(isolated_fixture_enabled){}
    OfflineLiveSession(const OfflineLiveSession&)=delete;
    OfflineLiveSession& operator=(const OfflineLiveSession&)=delete;
    ~OfflineLiveSession(){try{cancel();}catch(...){}}

    LiveStatus start(const vs::SessionConfirmation& confirmation,const std::string& trusted_model,
                     vs::SessionHandle& out,std::string& wire) {
        out={};ph::wipe_string(wire);
        std::lock_guard<std::mutex> lock(mu_);
        if(!fixture_enabled_)return LiveStatus::Disabled;
        if(active_.instance_id&&model_.session_is_current(active_))return LiveStatus::Busy;
        clear_locked();
        if(confirmation.kind!=vs::SessionKind::Live||!setup_message(trusted_model,wire))return LiveStatus::Rejected;
        if(model_.start_session(confirmation,out,trusted_model)!=vs::VoiceStatus::Ok){ph::wipe_string(wire);out={};return LiveStatus::Disabled;}
        try{active_=out;phase_=LivePhase::AwaitSetup;}
        catch(...){(void)model_.stop_session_if_current(out);clear_locked();out={};ph::wipe_string(wire);return LiveStatus::Rejected;}
        return LiveStatus::Ok;
    }

    LiveStatus begin_turn(const vs::SessionHandle& h,std::string& wire){
        ph::wipe_string(wire);
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(h))return LiveStatus::Stale;
        if(phase_!=LivePhase::Ready||!queue_.empty()||outstanding_)return LiveStatus::Busy;
        if(generation_==std::numeric_limits<std::uint64_t>::max()){terminate_locked();return LiveStatus::OverBudget;}
        wire=kActivityStart;++generation_;have_frame_=false;generation_complete_=false;phase_=LivePhase::Sending;
        return LiveStatus::Ok;
    }

    LiveStatus audio_frame(const vs::SessionHandle& h,std::uint64_t frame_seq,const vs::SyntheticAudioFrame& meta,
                           const std::vector<std::uint8_t>& pcm,std::string& wire){
        ph::wipe_string(wire);
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(h))return LiveStatus::Stale;
        if(phase_!=LivePhase::Sending)return LiveStatus::OutOfOrder;
        if(meta.byte_len!=pcm.size()||!audio_message(pcm,wire)||
            model_.accept_audio_frame(h,frame_seq,meta)!=vs::VoiceStatus::Ok){
            ph::wipe_string(wire);terminate_locked();return LiveStatus::InvalidFrame;
        }
        have_frame_=true;return LiveStatus::Ok;
    }

    LiveStatus end_turn(const vs::SessionHandle& h,std::string& wire){
        ph::wipe_string(wire);
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(h))return LiveStatus::Stale;
        if(phase_!=LivePhase::Sending||!have_frame_)return LiveStatus::OutOfOrder;
        wire=kActivityEnd;phase_=LivePhase::Receiving;return LiveStatus::Ok;
    }

    // The trusted ordered socket driver must capture the current turn stamp
    // at receipt, never accept a turn identifier from provider payload.
    LiveStatus server_message(const vs::SessionHandle& h,std::uint64_t received_generation,const std::string& raw){
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(h))return LiveStatus::Stale;
        if(received_generation!=generation_)return LiveStatus::Stale;
        auto e=parse_server_message(raw);
        if(e.kind==EventKind::Invalid){terminate_locked();return LiveStatus::Rejected;}
        if(e.kind==EventKind::GoAway){terminate_locked();return LiveStatus::Closed;}
        if(phase_==LivePhase::AwaitSetup){
            if(e.kind!=EventKind::SetupComplete){terminate_locked();return LiveStatus::OutOfOrder;}
            phase_=LivePhase::Ready;return LiveStatus::Ok;
        }
        if(e.kind==EventKind::Usage)return LiveStatus::Ok;
        if(e.kind!=EventKind::Content||
            (phase_!=LivePhase::Receiving&&phase_!=LivePhase::InterruptedAwaitEnd)){
            terminate_locked();return LiveStatus::OutOfOrder;
        }
        // Count all valid received audio, even data discarded after interruption.
        // This is the session receive budget, separate from the playback queue.
        if(e.pcm.size()>kMaxPlaybackSessionBytes-total_bytes_){
            terminate_locked();return LiveStatus::OverBudget;
        }
        total_bytes_+=e.pcm.size();
        // Discard all queued and outstanding PCM on interruption. Old
        // generation tickets can never be used or acknowledged afterwards.
        if(e.interrupted){
            wipe_queue_locked();
            phase_=e.turn_complete?LivePhase::Ready:LivePhase::InterruptedAwaitEnd;
            return LiveStatus::Interrupted;
        }
        if(phase_==LivePhase::InterruptedAwaitEnd){
            if(e.turn_complete)phase_=LivePhase::Ready;
            return LiveStatus::Interrupted; // discard late PCM, no playback
        }
        if(generation_complete_&&(!e.pcm.empty()||e.generation_complete)){terminate_locked();return LiveStatus::OutOfOrder;}
        if(!e.pcm.empty()){
            if(e.pcm.size()>kMaxPlaybackQueueBytes-queued_bytes_||
                queue_.size()+(outstanding_?1U:0U)>=kMaxPlaybackChunks||
                sequence_==std::numeric_limits<std::uint64_t>::max()){
                terminate_locked();return LiveStatus::OverBudget;
            }
            const auto bytes=e.pcm.size();
            try{queue_.push_back(PlaybackTicket{active_,generation_,++sequence_,std::move(e.pcm)});}
            catch(...){terminate_locked();return LiveStatus::Rejected;}
            queued_bytes_+=bytes;
        }
        if(e.generation_complete)generation_complete_=true;
        if(e.turn_complete)phase_=LivePhase::Ready;
        return LiveStatus::Ok;
    }

    // One ticket in flight; queue limit includes it. The host may only play
    // the exact validated bytes while the ticket remains current, and must
    // physically abort playback on host revocation/interrupted event.
    std::optional<PlaybackTicket> take_playback(const vs::SessionHandle& h){
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(h)||outstanding_||queue_.empty())return std::nullopt;
        outstanding_.emplace(std::move(queue_.front()));queue_.pop_front();
        return outstanding_;
    }
    bool can_play(const PlaybackTicket& t){
        std::lock_guard<std::mutex> lock(mu_);
        return current_locked(t.session)&&outstanding_&&same_ticket(t,*outstanding_);
    }
    bool acknowledge_playback(const PlaybackTicket& t){
        std::lock_guard<std::mutex> lock(mu_);
        if(!current_locked(t.session)||!outstanding_||!same_ticket(t,*outstanding_))return false;
        queued_bytes_-=outstanding_->pcm24k.size();wipe_audio(outstanding_->pcm24k);outstanding_.reset();return true;
    }
    std::uint64_t current_generation(){
        std::lock_guard<std::mutex> lock(mu_);
        if(active_.instance_id&&!model_.session_is_current(active_))terminate_locked();
        return generation_;
    }
    LivePhase phase(){
        std::lock_guard<std::mutex> lock(mu_);
        if(active_.instance_id&&!model_.session_is_current(active_))terminate_locked();
        return phase_;
    }
    // A socket may abruptly close without a provider GoAway. The trusted
    // adapter supplies the exact session captured at socket creation, not
    // an ID extracted from close payload/reason. There is one logical socket
    // for each explicit confirmation, no reconnection or resumption here.
    // A delayed close callback from an old socket must not revoke a newer
    // confirmation/session. No close code or arbitrary reason is processed.
    bool transport_current(const vs::SessionHandle& h){
        std::lock_guard<std::mutex> lock(mu_);
        return current_locked(h);
    }
    LiveStatus transport_closed(const vs::SessionHandle& h){
        std::lock_guard<std::mutex> lock(mu_);
        if(!same_session(active_,h))return LiveStatus::Stale;
        terminate_locked();
        return LiveStatus::Closed;
    }
    void cancel(){std::lock_guard<std::mutex> lock(mu_);terminate_locked();}

private:
    bool current_locked(const vs::SessionHandle& h){
        if(!same_session(active_,h))return false;
        if(!model_.session_is_current(active_)){terminate_locked();return false;}
        return true;
    }
    void wipe_queue_locked()noexcept{
        for(auto& t:queue_)wipe_audio(t.pcm24k);
        queue_.clear();
        if(outstanding_)wipe_audio(outstanding_->pcm24k);
        outstanding_.reset();queued_bytes_=0;
    }
    void clear_locked()noexcept{
        wipe_queue_locked();active_={};phase_=LivePhase::Closed;generation_=sequence_=0;total_bytes_=0;
        have_frame_=generation_complete_=false;
    }
    void terminate_locked(){
        if(active_.instance_id)(void)model_.stop_session_if_current(active_);
        clear_locked();
    }
    vs::VoiceSessionModel& model_;
    const bool fixture_enabled_;
    std::mutex mu_;
    vs::SessionHandle active_;
    LivePhase phase_=LivePhase::Closed;
    std::uint64_t generation_=0,sequence_=0;
    std::size_t queued_bytes_=0,total_bytes_=0;
    bool have_frame_=false,generation_complete_=false;
    std::deque<PlaybackTicket> queue_;
    std::optional<PlaybackTicket> outstanding_;
};
} // namespace hagemi::live_runtime
