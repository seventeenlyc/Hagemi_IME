#pragma once
#include "trusted_focus_gate.hpp"
#include <condition_variable>
#include <memory>
#include <optional>
#include <thread>

namespace hagemi::ipc::product_association {

// Explicit offline backend queue. One executing request, one pending latest
// request, one unconsumed result. The owner serializes submission, revocation
// and polling with its current host binding. No IO on the caller thread;
// shutdown/join must run off the input/UI thread. Not a production call site.
template<class Dispatcher>
class LatestAssociationQueueOwner {
public:
    explicit LatestAssociationQueueOwner(Dispatcher& dispatcher,
                                    bool isolated_fixture_enabled=false)
        : dispatcher_(dispatcher) {
        if (isolated_fixture_enabled) {
            running_=true;
            thread_=std::thread([this]{ run(); });
        }
    }
    ~LatestAssociationQueueOwner() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_=false;
            clear_locked();
        }
        wake_.notify_one();
        if(thread_.joinable()) thread_.join();
    }
    LatestAssociationQueueOwner(const LatestAssociationQueueOwner&)=delete;
    LatestAssociationQueueOwner& operator=(const LatestAssociationQueueOwner&)=delete;

    // A new composition supersedes ALL prior queued/active/completed work.
    // Invalid inputs also revoke the previous ticket. The local ticket is
    // never an authorization stamp and must not be sent to a provider.
    std::uint64_t submit(SuggestionRole role,const Request& request) {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_locked();
        if(!running_ || highest_==std::numeric_limits<std::uint64_t>::max()) return 0;
        try {
            auto job=std::make_shared<Job>();
            if(!encode_request(role,request,job->frame)) return 0;
            job->ticket=++highest_;
            latest_=job->ticket;
            pending_=std::move(job);
            wake_.notify_one();
            return latest_;
        } catch (...) { return 0; }
    }

    // Cancels cooperatively and discards any result, but never waits on
    // provider IO. The independent focus/reload gate still revokes authority.
    void revoke() {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_locked();
    }

    // Readiness contains no response bytes and grants no authority.
    bool has_completed(std::uint64_t ticket) {
        std::lock_guard<std::mutex> lock(mutex_);
        return ticket && ticket==latest_ && completed_ && completed_->ticket==ticket;
    }

    // Poll only the owner's current ticket. Raw frame is NOT an authority
    // grant; caller must still run ReplyGate / HostSelectionLease against its
    // live binding, freshness and explicit selection policy before display.
    std::optional<DispatchStatus> take(std::uint64_t ticket,std::string& reply) {
        ph::wipe_string(reply);
        std::lock_guard<std::mutex> lock(mutex_);
        if(!ticket || ticket!=latest_ || !completed_ || completed_->ticket!=ticket)
            return std::nullopt;
        const auto status=completed_->status;
        if(status==DispatchStatus::Reply) reply.swap(completed_->reply);
        completed_.reset();
        return status;
    }

private:
    struct Job {
        std::uint64_t ticket=0;
        std::string frame,reply;
        ph::CancelToken cancel;
        DispatchStatus status=DispatchStatus::WorkerRejected;
        ~Job(){ph::wipe_string(frame);ph::wipe_string(reply);}
    };
    void clear_locked() noexcept {
        latest_=0;
        if(active_) active_->cancel.cancel();
        pending_.reset();
        completed_.reset();
    }
    void run() noexcept {
        try {
            for(;;) {
                std::shared_ptr<Job> job;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    wake_.wait(lock,[this]{return !running_||pending_!=nullptr;});
                    if(!running_) return;
                    job=std::move(pending_);
                    active_=job;
                }
                // Never execute a provider or hold a focus lock under the
                // queue mutex. A racing supersession cancels the same token.
                try {
                    if(!job->cancel.is_cancelled())
                        job->status=dispatcher_.dispatch(SuggestionRole::AuthorizedSuggestion,
                            job->frame,job->cancel,job->reply);
                    else job->status=DispatchStatus::Cancelled;
                } catch (...) { job->status=DispatchStatus::WorkerRejected; }
                ph::wipe_string(job->frame);
                if(job->status!=DispatchStatus::Reply) ph::wipe_string(job->reply);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    active_.reset();
                    if(running_ && latest_==job->ticket && !job->cancel.is_cancelled())
                        completed_=std::move(job);
                }
            }
        } catch (...) {
            // A synchronization failure faults this owner; no restart.
            try {
                std::lock_guard<std::mutex> lock(mutex_);
                active_.reset();
                running_=false;
                clear_locked();
            } catch (...) {}
        }
    }
    Dispatcher& dispatcher_; // must outlive the joined owner
    std::mutex mutex_;
    std::condition_variable wake_;
    bool running_=false;
    std::uint64_t highest_=0,latest_=0;
    std::shared_ptr<Job> pending_,completed_,active_; // owner keeps in-flight token alive
    std::thread thread_;
};
using LatestAssociationQueue=LatestAssociationQueueOwner<FocusBoundOfflineDispatcher>;
} // namespace hagemi::ipc::product_association
