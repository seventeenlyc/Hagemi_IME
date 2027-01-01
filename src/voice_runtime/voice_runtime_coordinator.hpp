#pragma once

#include "voice_runtime_types.hpp"
#include "voice_session_model.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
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
//   MUST NOT re-enter this coordinator. The model, services and clock must
//   outlive all coordinator calls; join in-flight calls before destruction.
// - An I/O lease serializes callbacks without holding the state mutex. Host
//   cancellation invalidates the exact model handle immediately. If a callback
//   is in flight, its owner defers exactly-once cleanup until that callback
//   returns; new starts/pumps cannot borrow the same resources meanwhile.
//   Logical cancellation does not promise physical interruption of a callback.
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
        // Normal C++ lifetime rule: callers must have joined in-flight methods
        // before destroying this object or its borrowed services.
        try { stop(); } catch (...) {}
    }

    AsrVoiceRuntimeCoordinator(const AsrVoiceRuntimeCoordinator&) = delete;
    AsrVoiceRuntimeCoordinator& operator=(const AsrVoiceRuntimeCoordinator&) = delete;

    // Plain typing path: always works immediately without calling any voice callbacks.
    PlainTextInputResult handle_plain_text_input(const std::string& text) const {
        return PlainTextInputResult{true, text};
    }

    bool is_session_active() {
        std::unique_lock<std::mutex> lock(mutex_);
        return check_active_locked(lock);
    }

    std::size_t total_bytes_fed() const {
        std::unique_lock<std::mutex> lock(mutex_);
        return total_bytes_fed_;
    }

    std::uint64_t next_frame_seq() const {
        std::unique_lock<std::mutex> lock(mutex_);
        return next_frame_seq_;
    }

    std::uint64_t last_result_seq() const {
        std::unique_lock<std::mutex> lock(mutex_);
        return last_result_seq_;
    }

    // Returns at most ONE item: the single latest unconsumed, unexpired, model-current
    // ASR candidate. Historical candidates are replaced and never exposed to the UI.
    std::vector<hagemi::voice_session::VirtualCandidate> current_candidates() {
        std::unique_lock<std::mutex> lock(mutex_);
        std::vector<hagemi::voice_session::VirtualCandidate> out;
        if (!check_active_locked(lock) || !has_candidate_ || latest_candidate_.selected) {
            return out;
        }
        const auto& cand = latest_candidate_.candidate;
        if (!matches_active_asr_candidate_locked(cand)) {
            return out;
        }
        const std::uint64_t now = clock_.now_ms();
        if (now >= cand.expires_at_ms) {
            teardown_locked(lock, true);
            return out;
        }
        if (!model_.candidate_is_current(cand)) {
            // candidate_is_current itself can observe expiry/rollback.
            (void)check_active_locked(lock);
            return out;
        }
        out.push_back(cand);
        return out;
    }

    // Starts a new user-initiated ASR session using a valid single-use confirmation.
    // Never opens source or transcriber unless model_.start_session() succeeds.
    RuntimeOpResult start_asr(const hagemi::voice_session::SessionConfirmation& confirm,
                              std::string_view trusted_model = {}) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (confirm.kind != hagemi::voice_session::SessionKind::Asr) {
            return RuntimeOpResult::make(
                RuntimeStatus::InvalidState,
                hagemi::voice_session::VoiceStatus::UnknownKind);
        }
        if (!source_ || !transcriber_) {
            return RuntimeOpResult::make(RuntimeStatus::ServiceUnavailable);
        }

        // A duplicate or stale consent cannot tear down a live session.
        // If the old handle really expired or was superseded, clean up only
        // our resources. An in-flight callback must finish before a restart.
        if (check_active_locked(lock)) {
            return RuntimeOpResult::make(RuntimeStatus::InvalidState,
                hagemi::voice_session::VoiceStatus::SessionAlreadyActive);
        }
        if (io_in_flight_)
            return RuntimeOpResult::make(RuntimeStatus::OperationInFlight);

        hagemi::voice_session::SessionHandle handle;
        const auto st = model_.start_session(confirm, handle, trusted_model);
        if (st != hagemi::voice_session::VoiceStatus::Ok) {
            return RuntimeOpResult::make(RuntimeStatus::InvalidState, st);
        }
        if (handle.kind != hagemi::voice_session::SessionKind::Asr) {
            try {
                (void)model_.stop_session_if_current(handle);
            } catch (...) {
            }
            return RuntimeOpResult::make(
                RuntimeStatus::InvalidState,
                hagemi::voice_session::VoiceStatus::UnknownKind);
        }
        // Copy operation identity while locked; cancellation may clear the
        // member while callbacks use the separate local handle.
        try {
            active_handle_ = handle;
        } catch (...) {
            active_handle_ = hagemi::voice_session::SessionHandle{};
            (void)model_.stop_session_if_current(handle);
            return RuntimeOpResult::make(RuntimeStatus::InternalError);
        }
        owns_model_session_ = true;
        active_ = true;
        ScopedIo lease(*this, lock);

        // Mark source open_attempted BEFORE calling open() so a false return or throw
        // after partial allocation still triggers idempotent close(). Do NOT mark or
        // close transcriber_ because its open() has not been attempted yet.
        source_open_attempted_ = true;
        bool src_opened = false;
        try {
            src_opened = without_lock(lock, [&]() { return source_->open(handle, confirm.config); });
        } catch (...) {
            src_opened = false;
        }
        if (!matches_active_asr_handle_locked(handle) || !check_active_locked(lock))
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        if (!src_opened) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(RuntimeStatus::SourceOpenFailed);
        }

        // Mark transcriber open_attempted BEFORE calling open() so a false return or
        // throw closes BOTH source_ and transcriber_ exactly once each.
        transcriber_open_attempted_ = true;
        bool tr_opened = false;
        try {
            tr_opened = without_lock(lock, [&]() { return transcriber_->open(handle, confirm.config); });
        } catch (...) {
            tr_opened = false;
        }
        if (!matches_active_asr_handle_locked(handle) || !check_active_locked(lock))
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        if (!tr_opened) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(RuntimeStatus::TranscriberOpenFailed);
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
        std::unique_lock<std::mutex> lock(mutex_);
        if (io_in_flight_)
            return RuntimeOpResult::make(RuntimeStatus::OperationInFlight);
        if (!active_) {
            return RuntimeOpResult::make(RuntimeStatus::NoActiveSession);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.session_is_current(active_handle_)) {
            teardown_locked(lock, false);
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped, tick_st);
        }
        if (source_exhausted_) {
            return RuntimeOpResult::make(RuntimeStatus::SourceExhausted);
        }

        // Capture a complete operation handle before giving up the mutex.
        const auto operation_handle = active_handle_;
        ScopedIo lease(*this, lock);
        SyntheticPcmChunk chunk;
        RuntimeStatus read_st = RuntimeStatus::SourceReadFailed;
        try {
            read_st = without_lock(lock, [&]() { return source_->read_next_chunk(chunk); });
        } catch (...) {
            read_st = RuntimeStatus::SourceReadFailed;
        }
        if (!matches_active_asr_handle_locked(operation_handle) || !check_active_locked(lock))
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);

        if (read_st == RuntimeStatus::SourceExhausted) {
            // Release capture & transcriber immediately, but keep model session and
            // latest still-valid candidate selectable until original expiry or stop().
            source_exhausted_ = true;
            schedule_close_locked(lock);
            return RuntimeOpResult::make(RuntimeStatus::SourceExhausted);
        }
        if (read_st != RuntimeStatus::Ok) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(read_st);
        }

        // Enforce aggregate byte budget before passing frame downstream.
        if (chunk.pcm_bytes.size() > RuntimeLimits::kMaxFrameBytes ||
            chunk.pcm_bytes.size() > RuntimeLimits::kMaxTotalBytesPerSession - total_bytes_fed_) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(
                RuntimeStatus::ByteBudgetExceeded,
                hagemi::voice_session::VoiceStatus::FrameLimitExceeded);
        }

        const std::uint64_t frame_seq = next_frame_seq_;
        const auto frame_st = model_.accept_audio_frame(
            active_handle_, frame_seq, chunk.to_frame_metadata());
        if (frame_st != hagemi::voice_session::VoiceStatus::Ok) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(RuntimeStatus::FrameRejected, frame_st);
        }

        ++next_frame_seq_;
        total_bytes_fed_ += chunk.pcm_bytes.size();

        bool has_candidate = false;
        std::string text;
        RuntimeStatus tr_st = RuntimeStatus::TranscriberFailed;
        try {
            tr_st = without_lock(lock, [&]() {
                return transcriber_->feed_chunk(operation_handle, frame_seq, chunk, has_candidate, text);
            });
        } catch (...) {
            tr_st = RuntimeStatus::TranscriberFailed;
        }
        if (!matches_active_asr_handle_locked(operation_handle) || !check_active_locked(lock))
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        if (tr_st != RuntimeStatus::Ok) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(tr_st);
        }
        if (!has_candidate) {
            return RuntimeOpResult::make(RuntimeStatus::Ok);
        }

        if (last_result_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            teardown_locked(lock, true);
            return RuntimeOpResult::make(
                RuntimeStatus::ResultRejected,
                hagemi::voice_session::VoiceStatus::ResultLimitExceeded);
        }
        const std::uint64_t result_seq = last_result_seq_ + 1U;
        hagemi::voice_session::VirtualCandidate cand;
        const auto ing_st = model_.ingest_virtual_result(
            active_handle_, result_seq, text, cand);
        if (ing_st != hagemi::voice_session::VoiceStatus::Ok) {
            handle_model_ingest_error_locked(lock, ing_st);
            return RuntimeOpResult::make(RuntimeStatus::ResultRejected, ing_st);
        }
        if (cand.kind != hagemi::voice_session::SessionKind::Asr ||
            cand.instance_id != active_handle_.instance_id ||
            cand.session_seq != active_handle_.session_seq ||
            cand.result_seq != result_seq ||
            cand.text != text ||
            !model_.candidate_is_current(cand)) {
            teardown_locked(lock, true);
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
        std::unique_lock<std::mutex> lock(mutex_);
        if (!active_) {
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }
        if (io_in_flight_)
            return RuntimeOpResult::make(RuntimeStatus::OperationInFlight);
        if (!matches_active_asr_handle_locked(handle) || source_exhausted_) {
            return RuntimeOpResult::make(
                RuntimeStatus::StaleDropped,
                hagemi::voice_session::VoiceStatus::StaleSessionResultDropped);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.session_is_current(active_handle_)) {
            teardown_locked(lock, false);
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
            handle_model_ingest_error_locked(lock, ing_st);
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
            teardown_locked(lock, true);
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
        std::unique_lock<std::mutex> lock(mutex_);
        if (!active_) {
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }
        const auto tick_st = model_.tick();
        if (tick_st != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.session_is_current(active_handle_)) {
            teardown_locked(lock, false);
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
            teardown_locked(lock, true);
            return RuntimeOpResult::make(RuntimeStatus::CandidateExpired);
        }
        if (latest_candidate_.selected) {
            return RuntimeOpResult::make(RuntimeStatus::CandidateAlreadySelected);
        }
        if (!model_.candidate_is_current(cand)) {
            (void)check_active_locked(lock);
            return RuntimeOpResult::make(RuntimeStatus::StaleDropped);
        }

        // Allocate the output first so allocation failure cannot silently
        // consume an otherwise valid candidate.
        std::string selected = cand.text;
        out_selected_text = std::move(selected);
        latest_candidate_.selected = true;
        return RuntimeOpResult::make(RuntimeStatus::Ok);
    }

    // Host lifecycle hooks: immediately terminate session and drop buffered candidate.
    void on_focus_change(const std::string& new_focus_id) {
        std::unique_lock<std::mutex> lock(mutex_);
        model_.on_focus_change(new_focus_id);
        teardown_locked(lock, false);
    }

    void on_permission_change(std::uint64_t new_permission_epoch,
                              bool asr_granted,
                              bool live_granted) {
        std::unique_lock<std::mutex> lock(mutex_);
        model_.on_permission_change(new_permission_epoch, asr_granted, live_granted);
        teardown_locked(lock, false);
    }

    void on_lock_screen() {
        std::unique_lock<std::mutex> lock(mutex_);
        model_.on_lock_screen();
        teardown_locked(lock, false);
    }

    void on_disable_asr() {
        std::unique_lock<std::mutex> lock(mutex_);
        model_.set_enabled(hagemi::voice_session::SessionKind::Asr, false);
        teardown_locked(lock, false);
    }

    void on_tick() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (model_.tick() != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.session_is_current(active_handle_)) {
            teardown_locked(lock, false);
        }
    }

    // Idempotent stop & resource cleanup (safe to call multiple times and from destructor).
    // Does NOT call model_.stop_session() unless this coordinator owns an active ASR session,
    // so an inactive coordinator never revokes another pending confirmation token.
    void stop() {
        std::unique_lock<std::mutex> lock(mutex_);
        teardown_locked(lock, true);
    }

private:
    using Lock = std::unique_lock<std::mutex>;

    // An operation owns the services through callback return and deferred
    // close. Other calls may invalidate state but may never race close/open.
    class ScopedIo {
    public:
        ScopedIo(AsrVoiceRuntimeCoordinator& owner, Lock& lock) noexcept
            : owner_(owner), lock_(lock), exceptions_on_entry_(std::uncaught_exceptions()) {
            owner_.io_in_flight_ = true;
        }
        ~ScopedIo() noexcept {
            // If a model/string operation unexpectedly throws while owning
            // the lease, fail closed and still retire opened resources.
            try {
                if (std::uncaught_exceptions() > exceptions_on_entry_)
                    owner_.teardown_locked(lock_, true);
                owner_.finish_io_locked(lock_);
            } catch (...) {
                // A mutex failure while reacquiring during cleanup cannot
                // be repaired safely here. Never release the borrow flag
                // in that case or admit another callback to those resources.
            }
        }
        ScopedIo(const ScopedIo&) = delete;
        ScopedIo& operator=(const ScopedIo&) = delete;
    private:
        AsrVoiceRuntimeCoordinator& owner_;
        Lock& lock_;
        int exceptions_on_entry_;
    };

    template <typename Callback>
    static auto without_lock(Lock& lock, Callback&& callback) -> decltype(callback()) {
        lock.unlock();
        try {
            auto value = callback();
            lock.lock();
            return value;
        } catch (...) {
            if (!lock.owns_lock()) lock.lock();
            throw;
        }
    }

    bool check_active_locked(Lock& lock) {
        if (!active_) return false;
        if (model_.tick() != hagemi::voice_session::VoiceStatus::Ok ||
            !model_.session_is_current(active_handle_)) {
            teardown_locked(lock, false);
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

    void handle_model_ingest_error_locked(Lock& lock, hagemi::voice_session::VoiceStatus st) {
        const bool still_active =
            (model_.tick() == hagemi::voice_session::VoiceStatus::Ok &&
             model_.session_is_current(active_handle_));
        if (!still_active) {
            teardown_locked(lock, false);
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
            teardown_locked(lock, true);
        }
    }

    // Mark close pending while a callback lease exists; its owner is the
    // sole permitted closer. No lock is held during close itself. A concurrent
    // cancellation can only change logical state; no new borrow is admitted.
    void schedule_close_locked(Lock& lock) {
        if (source_open_attempted_ || transcriber_open_attempted_) close_pending_ = true;
        if (!io_in_flight_ && close_pending_) {
            ScopedIo close_lease(*this, lock);
        }
    }

    void finish_io_locked(Lock& lock) {
        if (close_pending_) {
            const bool close_source = std::exchange(source_open_attempted_, false);
            const bool close_transcriber = std::exchange(transcriber_open_attempted_, false);
            close_pending_ = false;
            lock.unlock();
            if (source_ && close_source) source_->close();
            if (transcriber_ && close_transcriber) transcriber_->close();
            lock.lock();
            // No new opens are allowed while io_in_flight_ is true, so any
            // concurrent cancel during close cannot schedule a second close.
        }
        io_in_flight_ = false;
    }

    void teardown_locked(Lock& lock, bool stop_model) {
        if (stop_model && owns_model_session_) {
            try {
                (void)model_.stop_session_if_current(active_handle_);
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
        schedule_close_locked(lock);
    }

    const hagemi::voice_session::IClock& clock_;
    hagemi::voice_session::VoiceSessionModel& model_;
    ISyntheticAudioSource* source_ = nullptr;
    IVirtualTranscriber* transcriber_ = nullptr;

    mutable std::mutex mutex_;
    bool active_ = false;
    bool owns_model_session_ = false;
    bool io_in_flight_ = false;
    bool close_pending_ = false;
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