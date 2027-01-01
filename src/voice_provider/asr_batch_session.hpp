#pragma once
#include "gemini_asr_wire.hpp"
#include "voice_session/voice_session_model.hpp"
#include <memory>
#include <mutex>
#include <optional>

namespace hagemi::voice_provider {

// This test-only exchange has no OS credentials, SDK or WinHTTP implementation.
// A real provider adapter is a different reviewed task; this batch coordinator
// is never constructed by the production Worker in this slice.
class IOfflineAudioExchange {
public:
    virtual ~IOfflineAudioExchange() = default;
    virtual ph::HttpResponse exchange(const AsrWireRequest& request,
                                      const ph::CancelToken& cancellation) = 0;
};

enum class BatchStatus { Ok, Disabled, Busy, Stale, InvalidFrame, OverBudget,
                         Empty, Cancelled, WireRejected, ExchangeFailed, InvalidResult };

class AsrBatchSession {
public:
    explicit AsrBatchSession(vs::VoiceSessionModel& model,
                             std::shared_ptr<IOfflineAudioExchange> offline = {}) noexcept
        : model_(model), offline_(std::move(offline)) {}
    AsrBatchSession(const AsrBatchSession&) = delete;
    AsrBatchSession& operator=(const AsrBatchSession&) = delete;
    // Caller joins any in-flight finish() before destruction.
    ~AsrBatchSession() { try { cancel(); } catch (...) {} }

    BatchStatus start(const vs::SessionConfirmation& confirmation, const std::string& trusted_model,
                      vs::SessionHandle& out) {
        out={};
        std::lock_guard<std::mutex> lock(mu_);
        if (!offline_) return BatchStatus::Disabled;
        if (flight_) return BatchStatus::Busy;
        if (active_.instance_id && model_.session_is_current(active_)) return BatchStatus::Busy;
        clear_locked();
        if (confirmation.kind!=vs::SessionKind::Asr || !pw::is_valid_gemini_model(trusted_model))
            return BatchStatus::WireRejected;
        // Allocate before consuming the one-use user confirmation.
        std::string model_id=trusted_model;
        auto token=std::make_shared<ph::CancelToken>();
        pcm_.reserve(kMaxPcmBytes);
        if (model_.start_session(confirmation,out,trusted_model)!=vs::VoiceStatus::Ok) return BatchStatus::Disabled;
        try {
            active_=out;
            model_id_=std::move(model_id);
            token_=std::move(token);
        } catch (...) {
            (void)model_.stop_session_if_current(out);
            clear_locked();
            out={};
            return BatchStatus::WireRejected;
        }
        return BatchStatus::Ok;
    }

    BatchStatus append(const vs::SessionHandle& handle, std::uint64_t frame_seq,
                       const vs::SyntheticAudioFrame& metadata,
                       const std::vector<std::uint8_t>& pcm) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!matches(handle) || !model_.session_is_current(active_)) {
            if (matches(handle)) invalidate_locked();
            return BatchStatus::Stale;
        }
        if (flight_ || candidate_) return BatchStatus::Busy;
        if (metadata.byte_len!=pcm.size() || pcm.empty() || pcm.size()%2 ||
            pcm.size()>vs::VoiceLimits::kMaxFrameBytes) {
            invalidate_locked();
            return BatchStatus::InvalidFrame;
        }
        if (pcm.size()>kMaxPcmBytes-pcm_.size()) {
            invalidate_locked();
            return BatchStatus::OverBudget;
        }
        if (model_.accept_audio_frame(handle,frame_seq,metadata)!=vs::VoiceStatus::Ok) {
            invalidate_locked();
            return BatchStatus::InvalidFrame;
        }
        try { pcm_.insert(pcm_.end(),pcm.begin(),pcm.end()); }
        catch (...) { invalidate_locked(); return BatchStatus::OverBudget; }
        return BatchStatus::Ok;
    }

    // Called once at explicit utterance end on a worker thread, never a key/UI
    // callback. The in-flight exchange runs outside the lock; cancel revokes
    // immediately, and independently rechecked identity prevents stale return.
    BatchStatus finish(const vs::SessionHandle& handle, std::uint64_t result_seq,
                       vs::VirtualCandidate& out) {
        out={};
        std::vector<std::uint8_t> pcm;
        struct Wipe { std::vector<std::uint8_t>& bytes; ~Wipe(){wipe_pcm(bytes);} } wipe{pcm};
        std::shared_ptr<ph::CancelToken> token;
        std::string model_id;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!matches(handle) || !model_.session_is_current(active_)) {
                if (matches(handle)) invalidate_locked();
                return BatchStatus::Stale;
            }
            if (flight_ || candidate_) return BatchStatus::Busy;
            if (pcm_.empty() || result_seq==0) { invalidate_locked(); return BatchStatus::Empty; }
            // Copy only small non-secret config; move PCM once out of session.
            model_id=model_id_;
            token=token_;
            pcm.swap(pcm_);
            flight_=true;
        }
        BatchStatus status=BatchStatus::WireRejected;
        std::string text;
        struct WipeText { std::string& value; ~WipeText(){ph::wipe_string(value);} } text_wipe{text};
        try {
            AsrWireRequest req;
            const auto built=build_gemini_asr_request(model_id,pcm,*token,req);
            wipe_pcm(pcm);
            if (built==AsrWireStatus::Cancelled || token->is_cancelled()) status=BatchStatus::Cancelled;
            else if (built!=AsrWireStatus::Ok) status=BatchStatus::WireRejected;
            else if (!model_.session_is_current(handle)) status=BatchStatus::Stale;
            else if (token->is_cancelled()) status=BatchStatus::Cancelled;
            else {
                auto response=offline_->exchange(req,*token);
                req.clear();
                struct WipeResponse { std::string& body; ~WipeResponse(){ph::wipe_string(body);} } wipe_response{response.body};
                if (token->is_cancelled()) status=BatchStatus::Cancelled;
                else if (!response.ok()) status=BatchStatus::ExchangeFailed;
                else {
                    const auto parsed=parse_gemini_transcript(response.body,*token,text);
                    status=parsed==AsrWireStatus::Ok?BatchStatus::Ok:
                        (parsed==AsrWireStatus::Cancelled?BatchStatus::Cancelled:BatchStatus::InvalidResult);
                }
            }
        } catch (...) { status=BatchStatus::ExchangeFailed; }
        std::lock_guard<std::mutex> lock(mu_);
        flight_=false;
        // No new start was allowed during flight, even after cancel.
        if (token->is_cancelled()) { invalidate_locked(); return BatchStatus::Cancelled; }
        if (!matches(handle) || !model_.session_is_current(active_)) {
            invalidate_locked(); return BatchStatus::Stale;
        }
        if (status!=BatchStatus::Ok) { invalidate_locked(); return status; }
        try {
            vs::VirtualCandidate candidate;
            if (model_.ingest_virtual_result(active_,result_seq,text,candidate)!=vs::VoiceStatus::Ok ||
                !model_.candidate_is_current(candidate)) { invalidate_locked(); return BatchStatus::Stale; }
            candidate_=candidate;
            out=candidate;
            return BatchStatus::Ok;
        } catch (...) { out={}; invalidate_locked(); return BatchStatus::InvalidResult; }
    }

    // The owner can distinguish an expired/revoked stored candidate from an
    // unrelated/forged display value without copying the underlying text.
    bool has_current_candidate(const vs::SessionHandle& handle) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!matches(handle) || !candidate_) return false;
        if (!model_.candidate_is_current(*candidate_)) { invalidate_locked(); return false; }
        return true;
    }

    bool can_display(const vs::VirtualCandidate& candidate) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!candidate_) return false;
        if (!model_.candidate_is_current(*candidate_)) { invalidate_locked(); return false; }
        return same_candidate(*candidate_,candidate);
    }

    // One-shot candidate selection. Only returns text to trusted host; does
    // not inject into an app or promise that a stale host can commit it.
    bool select(const vs::VirtualCandidate& candidate, std::string& text) {
        ph::wipe_string(text);
        std::lock_guard<std::mutex> lock(mu_);
        if (!candidate_) return false;
        if (!model_.candidate_is_current(*candidate_)) { invalidate_locked(); return false; }
        if (!same_candidate(*candidate_,candidate)) return false;
        text=candidate_->text;
        // Stop only the exact active handle, which also revokes the model's
        // candidate. In the host, selection and final commit must be bound.
        if (model_.stop_session_if_current(active_)!=vs::VoiceStatus::Ok) {
            ph::wipe_string(text); invalidate_locked(); return false;
        }
        clear_locked();
        return true;
    }

    void cancel() {
        std::lock_guard<std::mutex> lock(mu_);
        invalidate_locked();
    }

private:
    bool matches(const vs::SessionHandle& h) const noexcept {
        return active_.instance_id && h.instance_id==active_.instance_id && h.kind==active_.kind &&
            h.session_seq==active_.session_seq && h.session_label==active_.session_label;
    }
    static bool same_candidate(const vs::VirtualCandidate& a,const vs::VirtualCandidate& b) noexcept {
        return !a.direct_commit_allowed && !b.direct_commit_allowed && a.instance_id==b.instance_id &&
            a.kind==b.kind && a.session_seq==b.session_seq && a.result_seq==b.result_seq &&
            a.expires_at_ms==b.expires_at_ms && vs::constant_time_equal_str(a.text,b.text);
    }
    void clear_locked() noexcept {
        wipe_pcm(pcm_);
        if (candidate_) ph::wipe_string(candidate_->text);
        candidate_.reset();
        token_.reset();
        active_={};
        model_id_.clear();
    }
    void invalidate_locked() {
        if (token_) token_->cancel();
        if (active_.instance_id) (void)model_.stop_session_if_current(active_);
        clear_locked();
        // flight_ remains true until the owning finish() returns.
    }
    vs::VoiceSessionModel& model_;
    const std::shared_ptr<IOfflineAudioExchange> offline_;
    std::mutex mu_;
    vs::SessionHandle active_;
    std::string model_id_;
    std::shared_ptr<ph::CancelToken> token_;
    std::vector<std::uint8_t> pcm_;
    std::optional<vs::VirtualCandidate> candidate_;
    bool flight_=false;
};
} // namespace hagemi::voice_provider
