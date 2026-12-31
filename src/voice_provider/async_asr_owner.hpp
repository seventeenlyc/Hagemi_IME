#pragma once
#include "asr_batch_session.hpp"
#include <condition_variable>
#include <thread>

namespace hagemi::voice_provider {

struct AsrCompletion {
    BatchStatus status=BatchStatus::Stale;
    vs::VirtualCandidate candidate;
};

// Explicit offline backend owner. Only the joined worker invokes finish and
// the injected exchange. The trusted host keeps the current session handle
// out-of-band; this class never captures microphone data or calls a provider.
// Join/destruction must run outside the host's key/UI callbacks.
class AsyncAsrOwner final {
public:
    explicit AsyncAsrOwner(vs::VoiceSessionModel& model,
                           std::shared_ptr<IOfflineAudioExchange> offline={})
        :session_(model,offline),enabled_(static_cast<bool>(offline)){
        if(enabled_)worker_=std::thread([this]{run();});
    }
    ~AsyncAsrOwner(){request_shutdown();if(worker_.joinable())worker_.join();}
    AsyncAsrOwner(const AsyncAsrOwner&)=delete;
    AsyncAsrOwner& operator=(const AsyncAsrOwner&)=delete;

    BatchStatus start(const vs::SessionConfirmation& confirmation,
                      const std::string& model,vs::SessionHandle& out){
        out={};std::lock_guard<std::mutex> lock(mu_);
        if(!enabled_||stopping_)return BatchStatus::Disabled;
        if(active_&&delivered_&&!session_.has_current_candidate(*active_))clear_locked();
        if(active_||pending_||running_)return BatchStatus::Busy;
        // Allocate the immutable shared handle before consuming confirmation.
        // Handoff to the worker is a noexcept shared_ptr copy, not a string
        // allocation after the caller has been promised one completion.
        try{
            auto owned=std::make_shared<vs::SessionHandle>();
            const auto status=session_.start(confirmation,model,*owned);
            if(status!=BatchStatus::Ok)return status;
            out=*owned;
            active_=std::move(owned);
            return BatchStatus::Ok;
        }catch(...){session_.cancel();clear_locked();out={};return BatchStatus::WireRejected;}
    }
    BatchStatus append(const vs::SessionHandle& h,std::uint64_t seq,
                       const vs::SyntheticAudioFrame& meta,const std::vector<std::uint8_t>& pcm){
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h))return BatchStatus::Stale;
        if(pending_||running_||completed_||delivered_)return BatchStatus::Busy;
        const auto status=session_.append(h,seq,meta,pcm);
        if(status!=BatchStatus::Ok){session_.cancel();clear_locked();}
        return status;
    }
    // Queue the one explicit utterance end without waiting for exchange.
    BatchStatus request_finish(const vs::SessionHandle& h,std::uint64_t result_seq){
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h))return BatchStatus::Stale;
        if(pending_||running_||completed_||delivered_)return BatchStatus::Busy;
        if(!result_seq){session_.cancel();clear_locked();return BatchStatus::Empty;}
        pending_=result_seq;wake_.notify_one();return BatchStatus::Ok;
    }
    // Completion is delivered once, and only while the exact candidate still
    // passes the underlying consent model. No auto selection on completion.
    std::optional<AsrCompletion> poll(const vs::SessionHandle& h){
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h)||!completed_)return std::nullopt;
        if(completed_->status==BatchStatus::Ok&&!session_.can_display(completed_->candidate)){
            session_.cancel();clear_locked();return AsrCompletion{BatchStatus::Stale,{}};
        }
        auto result=std::move(*completed_);completed_.reset();
        if(result.status==BatchStatus::Ok)delivered_=true;
        else clear_locked();
        return result;
    }
    bool can_display(const vs::SessionHandle& h,const vs::VirtualCandidate& c){
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h)||!delivered_)return false;
        if(session_.can_display(c))return true;
        if(!session_.has_current_candidate(h))clear_locked();
        return false;
    }
    bool select(const vs::SessionHandle& h,const vs::VirtualCandidate& c,std::string& text){
        ph::wipe_string(text);
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h)||!delivered_)return false;
        if(!session_.select(c,text)){
            if(!session_.has_current_candidate(h))clear_locked();
            return false;
        }
        clear_locked();return true;
    }
    // Exact cancellation: late events for an older handle cannot affect a
    // newer utterance. A cancelled exchange may still be physically running.
    bool cancel(const vs::SessionHandle& h){
        std::lock_guard<std::mutex> lock(mu_);
        if(!matches(h))return false;
        session_.cancel();clear_locked();wake_.notify_one();return true;
    }
    bool draining(){
        std::lock_guard<std::mutex> lock(mu_);return running_;
    }
    void request_shutdown(){
        std::lock_guard<std::mutex> lock(mu_);
        stopping_=true;session_.cancel();clear_locked();wake_.notify_one();
    }
private:
    bool matches(const vs::SessionHandle& h)const noexcept{
        return active_&&active_->instance_id&&active_->instance_id==h.instance_id&&
            active_->kind==h.kind&&active_->session_seq==h.session_seq&&active_->session_label==h.session_label;
    }
    void clear_locked()noexcept{
        if(completed_)ph::wipe_string(completed_->candidate.text);
        completed_.reset();active_={};pending_=0;delivered_=false;
    }
    void run(){
        for(;;){
            std::shared_ptr<const vs::SessionHandle> h;std::uint64_t seq=0;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock,[this]{return stopping_||pending_!=0;});
                if(stopping_)return;
                // No allocation or raw reference to mutable owner state.
                h=active_;
                seq=pending_;pending_=0;running_=true;
            }
            AsrCompletion result;
            try{result.status=session_.finish(*h,seq,result.candidate);}
            catch(...){result.status=BatchStatus::ExchangeFailed;}
            {
                std::lock_guard<std::mutex> lock(mu_);running_=false;
                if(stopping_||active_!=h){ph::wipe_string(result.candidate.text);continue;}
                if(result.status==BatchStatus::Ok&&!session_.can_display(result.candidate))
                    result.status=BatchStatus::Stale;
                if(result.status!=BatchStatus::Ok){
                    ph::wipe_string(result.candidate.text);result.candidate={};session_.cancel();
                }
                completed_.emplace(std::move(result));
            }
        }
    }
    AsrBatchSession session_;
    const bool enabled_;
    std::mutex mu_;
    std::condition_variable wake_;
    std::shared_ptr<const vs::SessionHandle> active_;
    std::optional<AsrCompletion> completed_;
    std::uint64_t pending_=0;
    bool running_=false,stopping_=false,delivered_=false;
    std::thread worker_;
};
} // namespace hagemi::voice_provider
