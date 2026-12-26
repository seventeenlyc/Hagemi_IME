#pragma once

#include "voice_runtime_types.hpp"
#include "voice_session_model.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <limits>
#include <utility>
#include <vector>

namespace hagemi::voice_runtime {



// Minimal synthetic offline ASR session coordinator built strictly on top of
// hagemi::voice_session::VoiceSessionModel (read-only reuse of its public API).
//
// Lifecycle & Threading Assumptions:
// - Single-coordinator / trusted-host in-memory model ONLY (NOT a cross-process
//   cryptographic credential). Only one active coordinator should manage ASR on a
//   given VoiceSessionModel instance at a time.
// - Input source and transcriber callbacks (open, read_next_chunk, feed_chunk, close)
//   MUST NOT re-enter this coordinator.
// - An inactive coordinator (or one that does not own an active ASR session) NEVER
//   calls model_.stop_session() on stop() or destruction, so it cannot revoke another
//   pending confirmation token.
//
// Guarantees:
// - Fail-closed: never opens input source or transcriber when disabled or unauthorized.
// - Accepts only user-initiated start backed by a single-use SessionConfirmation.
// - Only the single latest ASR candidate is retained, displayed, and authorized;
//   new results replace old ones. Display and explicit selection verify instance_id,
//   kind, session_seq, result_seq, full text, expiry, and model_.candidate_is_current()
//   as a required VoiceSessionModel API. Stale, non-ASR, and double-consumed items
//   are rejected with empty output.
// - Partial open() failure (return false or throw) calls idempotent close() on every
//   service whose open() was attempted, and NEVER closes services not attempted.
// - SourceExhausted closes capture & transcriber resources immediately while allowing
//   the last still-valid candidate to be explicitly selected within its original expiry
//   window; repeated pump/stop calls do not repeat close().
// - Plain text input path never invokes source/transcriber callbacks and remains
//   unaffected when voice is OFF or unavailable.
// - Synthetic offline simulation ONLY (no real microphone, network, or credentials).
class AsrVoiceRuntimeCoordinator {
public:
    AsrVoiceRuntimeCoordinator(const hagemi::voice_session::IClock& clock,
                               hagemi::voice_session::VoiceSessionModel& model,
                               ISyntheticAudioSource* source = nullptr,
                               IVirtualTranscriber* transcriber = nullptr) noexcept
        : clock_(clock),
          model_(model),
          source_(source),
          transcriber_(transcriber) {}

    ~AsrVoiceRuntimeCoordinator() noexcept {
        stop();
    }

    AsrVoiceRuntimeCoordinator(const AsrVoiceRuntimeCoordinator&) = delete;
    AsrVoiceRuntimeCoordinator& operator=(const AsrVoiceRuntimeCoordinator&) = delete;

    // Plain typing path: always works immediately without calling any voice callbacks.
    PlainTextInputResult handle_plain_text_input(const std::string& text) const {
        return PlainTextInputResult{true, text};
    }

    bool is_session_active() {
        std::lock_guard<std::mutex> lock(mutex_);
        return check_active_locked();
    }

    std::size_t total_bytes_fed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return total_bytes_fed_;
    }

    std::uint64_t next_frame_seq() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return next_frame_seq_;
    }

    std::uint64_t last_result_seq() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_result_seq_;
    }

    // Returns at most ONE item: the single latest unconsumed, unexpired, model-current
    // ASR candidate. Historical candidates are replaced and never exposed to the UI.
    std::vector<hagemi::voice_session::VirtualCandidate> current_candidates() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<hagemi::voice_session::VirtualCandidate> out;
        if (!check_active_locked() || !has_candidate_ || latest_candidate_.selected) {
            return out;
        }
        const auto& cand = latest_candidate_.candidate;
        if (!matches_active_asr_candidate_locked(cand)) {
            return out;
        }
        const std::uint64_t now = clock_.now_ms();
        if (now >= cand.expires_at_ms) {
            return out;
        }
        if (!model_.candidate_is_current(cand)) {
            return out;
        }
        out.push_back(cand);
        return out;
    }

    // Starts a new user-initiated ASR session using a valid single-use confirmation.
    // Never opens source or transcriber unless model_.start_session() succeeds.
    RuntimeOpResult start_asr(const hagemi::voice_session::SessionConfirmation& confirm) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (confirm.kind != hagemi::voice_session::SessionKind::Asr) {
            return RuntimeOpResult::make(
                RuntimeStatus::InvalidState,
                hagemi::voice_session::VoiceStatus::UnknownKind);
        }
        if (!source_ || !transcriber_) {
            return RuntimeOpResult::make(RuntimeStatus::ServiceUnavailable);
        }

        // Switching sessions immediately terminates and discards any previous runtime state
        // owned by this coordinator.
        if (active_ || owns_model_session_) {
            teardown_locked(true);
        }

        hagemi::voice_session::SessionHandle handle;
        const auto st = model_.start_session(confirm, handle);
        if (st != hagemi::voice_session::VoiceStatus::Ok) {
            return RuntimeOpResult::make(RuntimeStatus::InvalidState, st);
        }
        if (handle.kind != hagemi::voice_session::SessionKind::Asr) {
            try {
                (void)model_.stop_session(hagemi::voice_session::SessionKind::Asr);
            } catch (...) {
            }
            return RuntimeOpResult::make(
                RuntimeStatus::InvalidState,
                hagemi::voice_session::VoiceStatus::UnknownKind);
        }
        owns_model_session_ = true;
        active_ = true;
        active_handle_ = handle;

        // Mark source open_attempted BEFORE calling open() so a false return or throw
        // after partial allocation still triggers idempotent close(). Do NOT mark or
        // close transcriber_ because its open() has not been attempted yet.
        source_open_attempted_ = true;
        bool src_opened = false;
        try {
            src_opened = source_->open(handle, confirm.config);
        } catch (...) {
            src_opened = false;
        }
        if (!src_opened) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::SourceOpenFailed);
        }

        if (!check_active_locked()) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }

        // Mark transcriber open_attempted BEFORE calling open() so a false return or
        // throw closes BOTH source_ and transcriber_ exactly once each.
        transcriber_open_attempted_ = true;
        bool tr_opened = false;
        try {
            tr_opened = transcriber_->open(handle, confirm.config);
        } catch (...) {
            tr_opened = false;
        }
        if (!tr_opened) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::TranscriberOpenFailed);
        }

        if (!check_active_locked()) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        source_exhausted_ = false;
        next_frame_seq_ = 1U;
        last_result_seq_ = 0U;
        total_bytes_fed_ = 0U;
        has_candidate_ = false;
        latest_candidate_ = RuntimeCandidateEntry{};
        return RuntimeOpResult::make(RuntimeStatus::Ok);
    }

    // Reads one short PCM16 chunk, validates budgets & frame metadata via VoiceSessionModel,
    // feeds virtual transcriber, and stores only the single latest candidate (never direct commit).
    // On SourceExhausted, capture & transcriber resources are closed immediately while the
    // last still-valid candidate remains explicitly selectable until its original expiry.
    RuntimeOpResult pump_one_frame() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) {
            return RuntimeOpResult::make(RuntimeStatus::NoActiveSession);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.indicators().asr_active) {
            teardown_locked(false);
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped, tick_st);
        }
        if (source_exhausted_) {
            return RuntimeOpResult::make(RuntimeStatus::SourceExhausted);
        }

        SyntheticPcmChunk chunk;
        RuntimeStatus read_st = RuntimeStatus::SourceReadFailed;
        try {
            read_st = source_->read_next_chunk(chunk);
        } catch (...) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::SourceReadFailed);
        }

        if (read_st == RuntimeStatus::SourceExhausted) {
            // Release capture & transcriber immediately, but keep model session and
            // latest still-valid candidate selectable until original expiry or stop().
            close_resources_noexcept_locked();
            source_exhausted_ = true;
            return RuntimeOpResult::make(RuntimeStatus::SourceExhausted);
        }
        if (read_st != RuntimeStatus::Ok) {
            teardown_locked(true);
            return RuntimeOpResult::make(read_st);
        }

        // Enforce aggregate byte budget before passing frame downstream.
        if (chunk.pcm_bytes.size() > RuntimeLimits::kMaxFrameBytes ||
            chunk.pcm_bytes.size() > RuntimeLimits::kMaxTotalBytesPerSession - total_bytes_fed_) {
            teardown_locked(true);
            return RuntimeOpResult::make(
                RuntimeStatus::ByteBudgetExceeded,
                hagemi::voice_session::VoiceStatus::FrameLimitExceeded);
        }

        const std::uint64_t frame_seq = next_frame_seq_;
        const auto frame_st = model_.accept_audio_frame(
            active_handle_, frame_seq, chunk.to_frame_metadata());
        if (frame_st != hagemi::voice_session::VoiceStatus::Ok) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::FrameRejected, frame_st);
        }

        ++next_frame_seq_;
        total_bytes_fed_ += chunk.pcm_bytes.size();

        bool has_candidate = false;
        std::string text;
        RuntimeStatus tr_st = RuntimeStatus::TranscriberFailed;
        try {
            tr_st = transcriber_->feed_chunk(
                active_handle_, frame_seq, chunk, has_candidate, text);
        } catch (...) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::TranscriberFailed);
        }
        if (tr_st != RuntimeStatus::Ok) {
            teardown_locked(true);
            return RuntimeOpResult::make(tr_st);
        }

        if (!check_active_locked()) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        if (!has_candidate) {
            return RuntimeOpResult::make(RuntimeStatus::Ok);
        }

        if (last_result_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            teardown_locked(true);
            return RuntimeOpResult::make(
                RuntimeStatus::ResultRejected,
                hagemi::voice_session::VoiceStatus::ResultLimitExceeded);
        }
        const std::uint64_t result_seq = last_result_seq_ + 1U;
        hagemi::voice_session::VirtualCandidate cand;
        const auto ing_st = model_.ingest_virtual_result(
            active_handle_, result_seq, text, cand);
        if (ing_st != hagemi::voice_session::VoiceStatus::Ok) {
            handle_model_ingest_error_locked(ing_st);
            return RuntimeOpResult::make(RuntimeStatus::ResultRejected, ing_st);
        }
        if (cand.kind != hagemi::voice_session::SessionKind::Asr ||
            cand.instance_id != active_handle_.instance_id ||
            cand.session_seq != active_handle_.session_seq ||
            cand.result_seq != result_seq ||
            cand.text != text ||
            !model_.candidate_is_current(cand)) {
            teardown_locked(true);
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }

        last_result_seq_ = result_seq;
        // Replace old candidate; historical items are never retained or shown to UI.
        latest_candidate_ = RuntimeCandidateEntry{std::move(cand), false};
        has_candidate_ = true;
        return RuntimeOpResult::make(RuntimeStatus::Ok);
    }

    // Allows testing/handling of delayed or out-of-band virtual results.
    // Verifies the FULL active ASR handle (kind, instance_id, session_seq, session_label)
    // BEFORE calling model_, so Live/old-instance/old-session inputs never touch model_
    // or disturb last_result_seq_.
    RuntimeOpResult ingest_external_virtual_result(
        const hagemi::voice_session::SessionHandle& handle,
        std::uint64_t result_seq,
        const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) {
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }
        if (!matches_active_asr_handle_locked(handle) || source_exhausted_) {
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.indicators().asr_active) {
            teardown_locked(false);
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped, tick_st);
        }
        if (result_seq == 0U || result_seq <= last_result_seq_) {
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }

        hagemi::voice_session::VirtualCandidate cand;
        const auto ing_st = model_.ingest_virtual_result(handle, result_seq, text, cand);
        if (ing_st != hagemi::voice_session::VoiceStatus::Ok) {
            handle_model_ingest_error_locked(ing_st);
            if (ing_st == hagemi::voice_session::VoiceStatus::StaleSessionResultDropped) {
                return RuntimeOpResult::make(RuntimeStatus::StaleDropped, ing_st);
            }
            return RuntimeOpResult::make(RuntimeStatus::ResultRejected, ing_st);
        }
        if (cand.kind != hagemi::voice_session::SessionKind::Asr ||
            cand.instance_id != active_handle_.instance_id ||
            cand.session_seq != active_handle_.session_seq ||
            cand.result_seq != result_seq ||
            cand.text != text ||
            !model_.candidate_is_current(cand)) {
            teardown_locked(true);
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }

        last_result_seq_ = result_seq;
        // Replace old candidate; historical items are never retained or shown to UI.
        latest_candidate_ = RuntimeCandidateEntry{std::move(cand), false};
        has_candidate_ = true;
        return RuntimeOpResult::make(RuntimeStatus::Ok);
    }

    // Re-verifies active ASR session, instance, kind, session_seq, result_seq, full text,
    // expiry, single-use selection, and model_.candidate_is_current() strictly BEFORE
    // returning text for explicit user-confirmed insertion.
    // On any rejection, out_selected_text is guaranteed to be empty.
    RuntimeOpResult verify_and_select_candidate(std::uint64_t session_seq,
                                                std::uint64_t result_seq,
                                                std::string& out_selected_text) {
        out_selected_text.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.indicators().asr_active) {
            teardown_locked(false);
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped, tick_st);
        }
        if (active_handle_.kind != hagemi::voice_session::SessionKind::Asr ||
            active_handle_.session_seq != session_seq) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        if (!has_candidate_) {
            return RuntimeOpResult::make(RuntimeStatus::CandidateNotFound);
        }

        const auto& cand = latest_candidate_.candidate;
        // Older or mismatched result_seq is stale and rejected with empty output.
        if (cand.kind != hagemi::voice_session::SessionKind::Asr ||
            cand.instance_id != active_handle_.instance_id ||
            cand.session_seq != session_seq ||
            cand.result_seq != result_seq ||
            cand.result_seq != last_result_seq_) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        const std::uint64_t now = clock_.now_ms();
        if (now >= cand.expires_at_ms) {
            teardown_locked(true);
            return RuntimeOpResult::make(RuntimeStatus::CandidateExpired);
        }
        if (latest_candidate_.selected) {
            return RuntimeOpResult::make(RuntimeStatus::CandidateAlreadySelected);
        }
        if (!model_.candidate_is_current(cand)) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }

        latest_candidate_.selected = true;
        out_selected_text = cand.text;
        return RuntimeOpResult::make(RuntimeStatus::Ok);
    }

    // Host lifecycle hooks: immediately terminate session and drop buffered candidate.
    void on_focus_change(const std::string& new_focus_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.on_focus_change(new_focus_id);
        teardown_locked(false);
    }

    void on_permission_change(std::uint64_t new_permission_epoch,
                              bool asr_granted,
                              bool live_granted) {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.on_permission_change(new_permission_epoch, asr_granted, live_granted);
        teardown_locked(false);
    }

    void on_lock_screen() {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.on_lock_screen();
        teardown_locked(false);
    }

    void on_disable_asr() {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.set_enabled(hagemi::voice_session::SessionKind::Asr, false);
        teardown_locked(false);
    }

    void on_tick() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (model_.tick() != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.indicators().asr_active) {
            teardown_locked(false);
        }
    }

    // Idempotent stop & resource cleanup (safe to call multiple times and from destructor).
    // Does NOT call model_.stop_session() unless this coordinator owns an active ASR session,
    // so an inactive coordinator never revokes another pending confirmation token.
    void stop() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        teardown_locked(true);
    }

private:
    bool check_active_locked() {
        if (!active_) return false;
        if (model_.tick() != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.indicators().asr_active) {
            teardown_locked(false);
            return false;
        }
        return true;
    }

    bool matches_active_asr_handle_locked(
        const hagemi::voice_session::SessionHandle& handle) const noexcept {
        return active_handle_.kind == hagemi::voice_session::SessionKind::Asr &&
               handle.kind == hagemi::voice_session::SessionKind::Asr &&
               handle.instance_id == active_handle_.instance_id &&
               handle.session_seq == active_handle_.session_seq &&
               handle.session_label == active_handle_.session_label;
    }

    bool matches_active_asr_candidate_locked(
        const hagemi::voice_session::VirtualCandidate& cand) const noexcept {
        return active_handle_.kind == hagemi::voice_session::SessionKind::Asr &&
               cand.kind == hagemi::voice_session::SessionKind::Asr &&
               cand.instance_id == active_handle_.instance_id &&
               cand.session_seq == active_handle_.session_seq &&
               cand.result_seq > 0U &&
               cand.result_seq == last_result_seq_;
    }

    void handle_model_ingest_error_locked(hagemi::voice_session::VoiceStatus st) noexcept {
        const bool still_active =
            (model_.tick() == hagemi::voice_session::VoiceStatus::Ok &&
             model_.indicators().asr_active);
        if (!still_active) {
            teardown_locked(false);
            return;
        }
        if (st == hagemi::voice_session::VoiceStatus::StaleSessionResultDropped ||
            st == hagemi::voice_session::VoiceStatus::DurationExceeded ||
            st == hagemi::voice_session::VoiceStatus::ResultLimitExceeded ||
            st == hagemi::voice_session::VoiceStatus::FrameLimitExceeded ||
            st == hagemi::voice_session::VoiceStatus::ClockRollback ||
            st == hagemi::voice_session::VoiceStatus::ConfirmationExpired ||
            st == hagemi::voice_session::VoiceStatus::ConfirmationRevoked ||
            st == hagemi::voice_session::VoiceStatus::PermissionDenied ||
            st == hagemi::voice_session::VoiceStatus::ScreenLocked ||
            st == hagemi::voice_session::VoiceStatus::NoActiveSession) {
            teardown_locked(true);
        }
    }

    void close_resources_noexcept_locked() noexcept {
        if (source_ && source_open_attempted_) {
            source_->close();
        }
        source_open_attempted_ = false;
        if (transcriber_ && transcriber_open_attempted_) {
            transcriber_->close();
        }
        transcriber_open_attempted_ = false;
    }

    void teardown_locked(bool stop_model) noexcept {
        close_resources_noexcept_locked();
        if (stop_model && owns_model_session_) {
            try {
                if (model_.tick() == hagemi::voice_session::VoiceStatus::Ok && model_.indicators().asr_active)
                    (void)model_.stop_session(hagemi::voice_session::SessionKind::Asr);
            } catch (...) {
            }
        }
        owns_model_session_ = false;
        active_ = false;
        source_exhausted_ = false;
        active_handle_ = hagemi::voice_session::SessionHandle{};
        next_frame_seq_ = 1U;
        last_result_seq_ = 0U;
        total_bytes_fed_ = 0U;
        has_candidate_ = false;
        latest_candidate_ = RuntimeCandidateEntry{};
    }

    const hagemi::voice_session::IClock& clock_;
    hagemi::voice_session::VoiceSessionModel& model_;
    ISyntheticAudioSource* source_ = nullptr;
    IVirtualTranscriber* transcriber_ = nullptr;

    mutable std::mutex mutex_;
    bool active_ = false;
    bool owns_model_session_ = false;
    bool source_open_attempted_ = false;
    bool transcriber_open_attempted_ = false;
    bool source_exhausted_ = false;
    hagemi::voice_session::SessionHandle active_handle_;
    std::uint64_t next_frame_seq_ = 1U;
    std::uint64_t last_result_seq_ = 0U;
    std::size_t total_bytes_fed_ = 0U;
    bool has_candidate_ = false;
    RuntimeCandidateEntry latest_candidate_;
};

}  // namespace hagemi::voice_runtime