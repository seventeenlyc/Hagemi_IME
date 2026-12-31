#pragma once
#include "offline_live_session.hpp"
#include <memory>
#include <utility>

namespace hagemi::live_runtime {

enum class SinkProgress { Pending, Complete, Fault };

// Synthetic, nonblocking backend sink contract. begin must copy only the
// supplied bounded PCM; no pointer retained. poll reports actual consumption,
// not mere queue admission, and releases consumed bytes on Complete. abort
// must discard any pending sink-owned bytes.
// Sink callbacks must never re-enter tick() or close() on this driver; the
// one serialized backend owner is the sole caller. This interface has no
// OS/audio implementation and does not authorize one.
class IOfflinePlaybackSink {
public:
    virtual ~IOfflinePlaybackSink()=default;
    virtual bool begin_pcm24k(const std::vector<std::uint8_t>& pcm)=0;
    virtual SinkProgress poll()=0;
    virtual void abort()noexcept=0;
};
enum class PlaybackProgress { Disabled, Idle, InFlight, Played, Revoked, Fault, Closed };

// Exactly one serialized backend owner for a confirmed Live socket. It only
// plays tickets obtained from OfflineLiveSession, never arbitrary caller PCM.
// Sink calls are isolated from session locks. An actual device adapter would
// additionally need proven interruption latency and independent hardware consent.
class OfflinePlaybackDriver final {
public:
    OfflinePlaybackDriver(OfflineLiveSession& session,vs::SessionHandle bound,
                          std::unique_ptr<IOfflinePlaybackSink> sink={})
        :session_(session),bound_(std::move(bound)),sink_(std::move(sink)){}
    ~OfflinePlaybackDriver(){try{close();}catch(...){}}
    OfflinePlaybackDriver(const OfflinePlaybackDriver&)=delete;
    OfflinePlaybackDriver& operator=(const OfflinePlaybackDriver&)=delete;

    // Backend timer or ordered owner calls tick, including when no transport
    // traffic arrives. Take at most one ticket per tick, no speculative reads.
    PlaybackProgress tick(){
        if(!sink_)return PlaybackProgress::Disabled;
        if(closed_)return PlaybackProgress::Closed;
        try{
            if(!session_.transport_current(bound_)){
                close();return PlaybackProgress::Closed;
            }
            if(ticket_){
                if(!session_.can_play(*ticket_)){discard();return PlaybackProgress::Revoked;}
                const auto progress=sink_->poll();
                if(!session_.can_play(*ticket_)){discard();return PlaybackProgress::Revoked;}
                if(progress==SinkProgress::Pending)return PlaybackProgress::InFlight;
                if(progress!=SinkProgress::Complete){close();return PlaybackProgress::Fault;}
                // Logical acknowledgement only after completed sink playback.
                // A rejected acknowledgement cannot be retagged or retried.
                if(!session_.acknowledge_playback(*ticket_)){discard();return PlaybackProgress::Revoked;}
                wipe_audio(ticket_->pcm24k);ticket_.reset();
                return PlaybackProgress::Played;
            }
            ticket_=session_.take_playback(bound_);
            if(!ticket_)return PlaybackProgress::Idle;
            if(!session_.can_play(*ticket_)){discard();return PlaybackProgress::Revoked;}
            if(ticket_->pcm24k.empty()||ticket_->pcm24k.size()%2||
               ticket_->pcm24k.size()>2*kMaxOutputPartBytes){close();return PlaybackProgress::Fault;}
            const bool started=sink_->begin_pcm24k(ticket_->pcm24k);
            if(!session_.can_play(*ticket_)){discard();return PlaybackProgress::Revoked;}
            if(!started){close();return PlaybackProgress::Fault;}
            return PlaybackProgress::InFlight;
        }catch(...){close();return PlaybackProgress::Fault;}
    }

    // Explicit interruption/lock/transport-close notification invokes tick or
    // close on the same owner thread. Only the exact bound old session may
    // be closed; a delayed old driver's destructor cannot revoke a new one.
    void close(){
        if(closed_)return;
        closed_=true;
        if(sink_){discard();(void)session_.transport_closed(bound_);}
    }

private:
    void discard()noexcept{
        if(sink_&&ticket_)sink_->abort();
        if(ticket_)wipe_audio(ticket_->pcm24k);
        ticket_.reset();
    }
    OfflineLiveSession& session_;
    const vs::SessionHandle bound_;
    std::unique_ptr<IOfflinePlaybackSink> sink_;
    std::optional<PlaybackTicket> ticket_;
    bool closed_=false;
};
} // namespace hagemi::live_runtime
