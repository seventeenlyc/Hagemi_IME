#pragma once
#include "ipc/protocol.hpp"
#include <chrono>
#include <optional>

namespace hagemi::ipc {
enum class ResponseAcceptStatus {
    Accepted, DroppedStaleEpoch, DroppedStaleSeq, DroppedUnknownRequest,
    DroppedCancelled, DroppedTimedOut, DroppedWorkerUnavailable,
    DroppedMismatchedResponse,
};

// In-memory, single-threaded model of the client contract. Native TSF transport
// must marshal callbacks onto its session thread; this class is not an IPC transport.
class AsyncClientStub {
    using Clock = std::chrono::steady_clock;
    struct Pending {
        std::string id;
        std::uint64_t seq;
        std::uint64_t epoch;
        Clock::time_point deadline;
    };
public:
    explicit AsyncClientStub(bool worker_online = true) : online_(worker_online) {}
    void set_worker_online(bool online) {
        if (online_ != online) pending_.reset();
        online_ = online;
    }
    bool worker_online() const { return online_; }
    std::uint64_t latest_seq() const { return seq_; }
    std::uint64_t latest_epoch() const { return epoch_; }

    bool submit_request(const SuggestFrameRequest& req, Clock::time_point now = Clock::now()) {
        // Each new composition supersedes the one outstanding request. Keep only
        // metadata: no input text, context, or unbounded cancellation history.
        if (req.cancel_epoch < epoch_ ||
            (req.cancel_epoch == epoch_ && req.seq <= seq_ && seen_)) return false;
        epoch_ = req.cancel_epoch;
        seq_ = req.seq;
        seen_ = true;
        pending_.reset();
        if (!online_ || req.sensitive_input || req.cancelled ||
            req.request_id.empty() || req.timeout_ms == 0) return false;
        pending_ = Pending{req.request_id, req.seq, req.cancel_epoch,
                           now + std::chrono::milliseconds(req.timeout_ms)};
        return true;
    }

    CancelFrame cancel_older_than(std::uint64_t new_seq, std::uint64_t new_epoch) {
        if (!seen_ || new_epoch > epoch_ ||
            (new_epoch == epoch_ && new_seq >= seq_)) {
            seq_ = new_seq;
            epoch_ = new_epoch;
            seen_ = true;
            pending_.reset();
        }
        return CancelFrame{"cancel_" + std::to_string(seq_), seq_, epoch_};
    }

    ResponseAcceptStatus handle_response(const SuggestFrameResponse& resp,
                                         Clock::time_point now = Clock::now()) {
        if (!online_) return ResponseAcceptStatus::DroppedWorkerUnavailable;
        if (resp.cancel_epoch < epoch_) return ResponseAcceptStatus::DroppedStaleEpoch;
        if (resp.cancel_epoch == epoch_ && resp.seq < seq_) return ResponseAcceptStatus::DroppedStaleSeq;
        if (!pending_ || resp.request_id != pending_->id) return ResponseAcceptStatus::DroppedUnknownRequest;
        if (resp.cancel_epoch != pending_->epoch || resp.seq != pending_->seq)
            return ResponseAcceptStatus::DroppedMismatchedResponse;
        const bool expired = now >= pending_->deadline;
        pending_.reset();
        if (resp.worker_unavailable) return ResponseAcceptStatus::DroppedWorkerUnavailable;
        if (resp.timed_out || expired) return ResponseAcceptStatus::DroppedTimedOut;
        return ResponseAcceptStatus::Accepted;
    }

    std::size_t inflight_count() const { return pending_ ? 1 : 0; }
private:
    bool online_ = true;
    bool seen_ = false;
    std::uint64_t seq_ = 0;
    std::uint64_t epoch_ = 0;
    std::optional<Pending> pending_;
};
} // namespace hagemi::ipc
