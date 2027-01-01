#pragma once

#include "voice_session_types.hpp"
#include "../app_settings/app_settings_types.hpp"
#include <string_view>

#include <atomic>
#include <limits>
#include <mutex>
#include <string>

namespace hagemi::voice_session {

// Pure in-memory, deterministic state model for independent ASR and Live voice sessions.
// - Trusted-host in-memory model ONLY; NOT a cross-process cryptographic credential.
// - No microphone, screen, document, network, personal config, or GitHub access.
// - Invalid host/focus/permission events invalidate host state, terminate active sessions,
//   and revoke pending confirmations until a valid HostContext is republished.
// - Enforces cumulative PCM16 sample duration budget, monotonic frame/result sequences,
//   auto-expiry on tick() and indicators(), and candidate-only output.
// Settings-bound mode is a trusted, in-process offline fixture boundary only.
// The caller supplies a fresh settings publication from its trusted source;
// no production broker/IPC authentication or hardware enablement is implied.
enum class VoiceAuthorityMode { LegacyOfflineFixture, SettingsBoundOfflineFixture };
struct VoiceSettingsPublication {
    std::uint64_t source_instance=0, generation=0, expires_at_ms=0;
    bool load_ok=false;
    app_settings::AppSettings settings;
};
inline constexpr std::uint64_t kVoiceSettingsMaxTtlMs=10000;

class VoiceSessionModel {
public:
    explicit VoiceSessionModel(const IClock& clock,
                               VoiceAuthorityMode mode=VoiceAuthorityMode::LegacyOfflineFixture)
        : clock_(clock), instance_id_(allocate_instance_id()),
          settings_bound_(mode==VoiceAuthorityMode::SettingsBoundOfflineFixture) {}

    VoiceSessionModel(const VoiceSessionModel&) = delete;
    VoiceSessionModel& operator=(const VoiceSessionModel&) = delete;

    std::uint64_t instance_id() const noexcept { return instance_id_; }
    bool is_valid_instance() const noexcept { return instance_id_ != 0; }

    void set_enabled(SessionKind kind, bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        ChannelState* ch = channel_locked(kind);
        if (!ch) return;
        // Existing fixtures may still explicitly configure ON/OFF. In the
        // settings-bound mode manual enables are never an alternate grant;
        // explicit disable revokes the whole current publication.
        if(settings_bound_){if(!enabled)revoke_settings_locked();return;}
        const bool was_enabled=ch->enabled;
        ch->enabled=enabled && instance_id_!=0;
        if (was_enabled && !ch->enabled) terminate_channel_locked(*ch);
    }

    bool is_enabled(SessionKind kind) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now=0;
        if(settings_bound_&&read_clock_locked(now)!=VoiceStatus::Ok)return false;
        const ChannelState* ch = channel_locked(kind);
        return ch ? ch->enabled : false;
    }

    // Authoritative snapshot copy, from a trusted offline owner. Markers
    // must strictly advance (source instance assigned monotonically by the
    // owner; generation monotonic within instance). Never grant from replay,
    // same-generation renewal, old instance, malformed or expired settings.
    // Even a valid new generation invalidates old candidates/confirmations.
    VoiceStatus publish_settings(const VoiceSettingsPublication& publication){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!settings_bound_)return VoiceStatus::InvalidInput;
        revoke_settings_locked();
        if(!publication.source_instance||!publication.generation||
           publication.source_instance<settings_source_||
           (publication.source_instance==settings_source_&&publication.generation<=settings_generation_))
            return VoiceStatus::ConfigMismatch;
        settings_source_=publication.source_instance;
        settings_generation_=publication.generation;
        std::uint64_t now=0;
        const auto status=read_clock_locked(now);
        if(status!=VoiceStatus::Ok)return status;
        const auto& cfg=publication.settings;
        if(!publication.load_ok||app_settings::validate_settings(cfg)!=app_settings::SettingsStatus::Ok||
           !now||publication.expires_at_ms<=now||
           publication.expires_at_ms-now>kVoiceSettingsMaxTtlMs)
            return VoiceStatus::InvalidInput;
        if(cfg.provider!=app_settings::ProviderChoice::GeminiApi||!cfg.effective_cloud_calls())
            return VoiceStatus::FeatureDisabled;
        try {
            settings_model_=std::string(normalized_model(cfg.model_id));
            settings_expires_=publication.expires_at_ms;
            asr_.enabled=instance_id_!=0&&cfg.effective_voice_input();
            live_.enabled=instance_id_!=0&&cfg.effective_live_companion();
            return VoiceStatus::Ok;
        }catch(...){revoke_settings_locked();return VoiceStatus::InvalidInput;}
    }

    void revoke_settings(){
        std::lock_guard<std::mutex> lock(mutex_);
        if(settings_bound_)revoke_settings_locked();
    }

    VoiceStatus configure(const SessionConfig& cfg) {
        std::lock_guard<std::mutex> lock(mutex_);
        ChannelState* ch = channel_locked(cfg.kind);
        if (!ch) return VoiceStatus::UnknownKind;
        ch->configured=false;
        terminate_channel_locked(*ch);
        if (!is_valid_session_config(cfg)) return VoiceStatus::InvalidInput;
        ch->config = cfg;
        ch->configured = true;
        return VoiceStatus::Ok;
    }

    // Trusted host publishes current authoritative context.
    // Invalid update clears host state and terminates ALL active sessions and pending confirmations.
    VoiceStatus update_host_context(const HostContext& ctx) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_valid_host_context(ctx)) {
            has_host_context_ = false;
            terminate_channel_locked(asr_);
            terminate_channel_locked(live_);
            return VoiceStatus::InvalidInput;
        }
        if (!has_host_context_ || current_context_ != ctx || ctx.screen_locked) {
            has_host_context_=false;
            terminate_channel_locked(asr_);
            terminate_channel_locked(live_);
            current_context_ = ctx;
            has_host_context_ = true;
        }
        return VoiceStatus::Ok;
    }

    void on_lock_screen() {
        std::lock_guard<std::mutex> lock(mutex_);
        current_context_.screen_locked = true;
        terminate_channel_locked(asr_);
        terminate_channel_locked(live_);
    }

    void on_focus_change(const std::string& /*new_focus_id*/) {
        std::lock_guard<std::mutex> lock(mutex_);
        // Even an apparently valid focus ID does not prove the new focus has
        // the old microphone grants. Require fresh authoritative publication.
        has_host_context_=false;
        terminate_channel_locked(asr_);
        terminate_channel_locked(live_);
    }

    void on_permission_change(std::uint64_t /*new_permission_epoch*/,
                              bool /*asr_granted*/, bool /*live_granted*/) {
        std::lock_guard<std::mutex> lock(mutex_);
        has_host_context_=false;
        terminate_channel_locked(asr_);
        terminate_channel_locked(live_);
    }

    // Explicit host timer tick to expire/rollback sessions and clear active indicators.
    VoiceStatus tick() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        return read_clock_locked(now);
    }

    // Automatically runs expiry/rollback cleanup so indicators never stay stale past deadline.
    ActiveIndicators indicators() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        (void)read_clock_locked(now);
        ActiveIndicators ind;
        ind.asr_active = (asr_.state == SessionState::Active);
        ind.live_active = (live_.state == SessionState::Active);
        ind.mic_indicator_visible = ind.asr_active || ind.live_active;
        ind.live_indicator_visible = ind.live_active;
        return ind;
    }

    VoiceStatus request_confirmation(SessionKind kind, SessionConfirmation& out_confirm) {
        out_confirm = SessionConfirmation{};
        if (kind != SessionKind::Asr && kind != SessionKind::Live) {
            return VoiceStatus::UnknownKind;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (instance_id_ == 0) {
            return VoiceStatus::CapacityExceeded;
        }
        std::uint64_t now = 0;
        const VoiceStatus clk_err = read_clock_locked(now);
        if (clk_err != VoiceStatus::Ok) {
            return clk_err;
        }
        if (!has_host_context_) {
            return VoiceStatus::HostContextMissing;
        }
        if (current_context_.screen_locked) {
            return VoiceStatus::ScreenLocked;
        }
        if (!has_channel_permission_locked(kind)) {
            return VoiceStatus::PermissionDenied;
        }
        ChannelState* ch = channel_locked(kind);
        if (!ch->enabled) {
            return VoiceStatus::FeatureDisabled;
        }
        if (!ch->configured) {
            return VoiceStatus::NotConfigured;
        }
        if (ch->state == SessionState::Active) {
            return VoiceStatus::SessionAlreadyActive;
        }
        if (ch->config.confirm_ttl_ms > std::numeric_limits<std::uint64_t>::max() - now) {
            return VoiceStatus::InvalidInput;
        }
        if (token_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            return VoiceStatus::CapacityExceeded;
        }

        const std::uint64_t tid = ++token_seq_;
        ch->state = SessionState::AwaitingConfirmation;
        ch->pending_token_id = make_token_id(instance_id_, kind, tid);
        ch->pending_config = ch->config;
        ch->pending_context = current_context_;
        ch->pending_expires_at_ms = now + ch->config.confirm_ttl_ms;
        ch->pending_consumed = false;
        ch->pending_revoked = false;

        out_confirm.instance_id = instance_id_;
        out_confirm.token_id = ch->pending_token_id;
        out_confirm.kind = kind;
        out_confirm.config = ch->pending_config;
        out_confirm.host_context = ch->pending_context;
        out_confirm.expires_at_ms = ch->pending_expires_at_ms;
        return VoiceStatus::Ok;
    }

    // Atomically consumes a single-use instance-scoped confirmation and starts the session.
    VoiceStatus start_session(const SessionConfirmation& confirm, SessionHandle& out_handle,
                              std::string_view trusted_model = {}) {
        out_handle = SessionHandle{};
        if (confirm.kind != SessionKind::Asr && confirm.kind != SessionKind::Live) {
            return VoiceStatus::UnknownKind;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (instance_id_ == 0) {
            return VoiceStatus::CapacityExceeded;
        }
        std::uint64_t now = 0;
        const VoiceStatus clk_err = read_clock_locked(now);
        if (clk_err != VoiceStatus::Ok) {
            return clk_err;
        }
        if (confirm.instance_id == 0 || confirm.instance_id != instance_id_) {
            return VoiceStatus::ConfirmationInvalid;
        }
        if (!has_host_context_) {
            return VoiceStatus::HostContextMissing;
        }
        if (current_context_.screen_locked) {
            terminate_channel_locked(asr_);
            terminate_channel_locked(live_);
            return VoiceStatus::ScreenLocked;
        }
        if (!has_channel_permission_locked(confirm.kind)) {
            terminate_channel_locked(*channel_locked(confirm.kind));
            return VoiceStatus::PermissionDenied;
        }
        ChannelState* ch = channel_locked(confirm.kind);
        if (!ch->enabled) {
            return VoiceStatus::FeatureDisabled;
        }
        if(settings_bound_&&(trusted_model.empty()||normalized_model(trusted_model)!=settings_model_))
            return VoiceStatus::ConfigMismatch;
        if (!ch->configured) {
            return VoiceStatus::NotConfigured;
        }
        if (!ch->last_expired_token_id.empty() &&
            constant_time_equal_str(ch->last_expired_token_id,confirm.token_id)) {
            return VoiceStatus::ConfirmationExpired;
        }
        if (ch->pending_consumed && constant_time_equal_str(ch->last_consumed_token_id, confirm.token_id)) {
            return VoiceStatus::ConfirmationAlreadyUsed;
        }
        if (ch->pending_revoked && constant_time_equal_str(ch->last_revoked_token_id, confirm.token_id)) {
            return VoiceStatus::ConfirmationRevoked;
        }
        if (ch->state == SessionState::Active) {
            return VoiceStatus::SessionAlreadyActive;
        }
        if (ch->state != SessionState::AwaitingConfirmation ||
            !constant_time_equal_str(ch->pending_token_id, confirm.token_id) ||
            confirm.expires_at_ms != ch->pending_expires_at_ms) {
            return VoiceStatus::ConfirmationInvalid;
        }
        if (now >= ch->pending_expires_at_ms) {
            terminate_channel_locked(*ch);
            return VoiceStatus::ConfirmationExpired;
        }
        if (confirm.config != ch->pending_config || confirm.config != ch->config) {
            terminate_channel_locked(*ch);
            return VoiceStatus::ConfigMismatch;
        }
        if (confirm.host_context != ch->pending_context || confirm.host_context != current_context_) {
            terminate_channel_locked(*ch);
            return VoiceStatus::ContextMismatch;
        }
        if (session_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            return VoiceStatus::CapacityExceeded;
        }
        if (ch->config.max_duration_ms > std::numeric_limits<std::uint64_t>::max() - now) {
            return VoiceStatus::InvalidInput;
        }

        // Single-use transition: AwaitingConfirmation -> Active.
        ch->last_consumed_token_id = ch->pending_token_id;
        ch->pending_consumed = true;
        ch->pending_token_id.clear();

        ch->state = SessionState::Active;
        ch->capture_admitted = false;
        ch->active_seq = ++session_seq_;
        ch->active_label = make_session_label(instance_id_, confirm.kind, ch->active_seq);
        ch->started_at_ms = now;
        ch->deadline_at_ms = now + ch->config.max_duration_ms;
        ch->frames_received = 0;
        ch->results_received = 0;
        ch->last_frame_seq = 0;
        ch->last_result_seq = 0;
        ch->accumulated_audio_ms = 0;

        out_handle.instance_id = instance_id_;
        out_handle.kind = confirm.kind;
        out_handle.session_seq = ch->active_seq;
        out_handle.session_label = ch->active_label;
        return VoiceStatus::Ok;
    }

    VoiceStatus stop_session(SessionKind kind) {
        if (kind != SessionKind::Asr && kind != SessionKind::Live) {
            return VoiceStatus::UnknownKind;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        ChannelState* ch = channel_locked(kind);
        if (ch->state != SessionState::Active && ch->state != SessionState::AwaitingConfirmation) {
            return VoiceStatus::NoActiveSession;
        }
        terminate_channel_locked(*ch);
        return VoiceStatus::Ok;
    }

    // Atomically validate the complete active session identity, including
    // expiry and current host context. The runtime uses this after returning
    // from an unlocked synthetic callback, not merely a channel-wide indicator.
    bool session_is_current(const SessionHandle& handle) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        if (read_clock_locked(now) != VoiceStatus::Ok) return false;
        const ChannelState* ch = channel_locked(handle.kind);
        return ch && is_matching_active_handle_locked(*ch, handle);
    }

    // Consume physical capture authorization exactly once for the current
    // confirmed session, independently of the device or lease object's lifetime.
    // Completion does not revoke the session needed for downstream results.
    bool try_admit_capture(const SessionHandle& handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        if (read_clock_locked(now) != VoiceStatus::Ok) return false;
        ChannelState* ch = channel_locked(handle.kind);
        if (!ch || !is_matching_active_handle_locked(*ch, handle) || ch->capture_admitted)
            return false;
        ch->capture_admitted = true;
        return true;
    }

    // Stop only the exact owned active session; never revoke a pending token
    // or a different/newer session, even if it uses the same channel.
    VoiceStatus stop_session_if_current(const SessionHandle& handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        const auto clock_status = read_clock_locked(now);
        if (clock_status != VoiceStatus::Ok) return clock_status;
        ChannelState* ch = channel_locked(handle.kind);
        if (!ch || !is_matching_active_handle_locked(*ch, handle))
            return VoiceStatus::StaleSessionResultDropped;
        terminate_channel_locked(*ch);
        return VoiceStatus::Ok;
    }

    // Validates synthetic audio frame metadata against active handle (instance + seq + label),
    // monotonic frame_seq, frame count limit, AND cumulative PCM16 sample duration budget.
    VoiceStatus accept_audio_frame(const SessionHandle& handle,
                                   std::uint64_t frame_seq,
                                   const SyntheticAudioFrame& frame) {
        if (handle.kind != SessionKind::Asr && handle.kind != SessionKind::Live) {
            return VoiceStatus::UnknownKind;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        const VoiceStatus clk_err = read_clock_locked(now);
        if (clk_err != VoiceStatus::Ok) {
            return clk_err;
        }
        ChannelState* ch = channel_locked(handle.kind);
        if (!is_matching_active_handle_locked(*ch, handle)) {
            return VoiceStatus::StaleSessionResultDropped;
        }
        if (now >= ch->deadline_at_ms) {
            terminate_channel_locked(*ch);
            return VoiceStatus::DurationExceeded;
        }
        if (frame_seq == 0 || frame_seq <= ch->last_frame_seq) {
            return VoiceStatus::OutOfOrderSequence;
        }
        if (frame.encoding != ch->config.encoding ||
            frame.sample_rate_hz != ch->config.sample_rate_hz ||
            frame.channels != ch->config.channels ||
            frame.bits_per_sample != ch->config.bits_per_sample ||
            frame.byte_len == 0 ||
            frame.byte_len > VoiceLimits::kMaxFrameBytes) {
            return VoiceStatus::InvalidAudioFrame;
        }
        const std::size_t bytes_per_sample =
            static_cast<std::size_t>(frame.channels) * static_cast<std::size_t>(frame.bits_per_sample / 8u);
        if (bytes_per_sample == 0 || (frame.byte_len % bytes_per_sample) != 0u) {
            return VoiceStatus::InvalidAudioFrame;
        }
        if (ch->frames_received >= ch->config.max_frames) {
            terminate_channel_locked(*ch);
            return VoiceStatus::FrameLimitExceeded;
        }
        const std::uint64_t sample_count = static_cast<std::uint64_t>(frame.byte_len / bytes_per_sample);
        // Round up fractional milliseconds so tiny frames cannot bypass the duration cap.
        const std::uint64_t frame_ms =
            (sample_count * 1000ull + (frame.sample_rate_hz - 1u)) / frame.sample_rate_hz;
        if (frame_ms > ch->config.max_duration_ms ||
            ch->accumulated_audio_ms > ch->config.max_duration_ms - frame_ms) {
            terminate_channel_locked(*ch);
            return VoiceStatus::DurationExceeded;
        }

        ch->last_frame_seq = frame_seq;
        ch->accumulated_audio_ms += frame_ms;
        ++ch->frames_received;
        return VoiceStatus::Ok;
    }

    // Ingests virtual transcript text with monotonic result_seq and strict handle verification.
    // Outputs candidate-only VirtualCandidate (direct_commit_allowed is ALWAYS false).
    VoiceStatus ingest_virtual_result(const SessionHandle& handle,
                                      std::uint64_t result_seq,
                                      const std::string& raw_text,
                                      VirtualCandidate& out_candidate) {
        out_candidate = VirtualCandidate{};
        if (handle.kind != SessionKind::Asr && handle.kind != SessionKind::Live) {
            return VoiceStatus::UnknownKind;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        const VoiceStatus clk_err = read_clock_locked(now);
        if (clk_err != VoiceStatus::Ok) {
            return clk_err;
        }
        ChannelState* ch = channel_locked(handle.kind);
        if (!is_matching_active_handle_locked(*ch, handle)) {
            return VoiceStatus::StaleSessionResultDropped;
        }
        if (now >= ch->deadline_at_ms) {
            terminate_channel_locked(*ch);
            return VoiceStatus::DurationExceeded;
        }
        if (result_seq == 0 || result_seq <= ch->last_result_seq) {
            return VoiceStatus::OutOfOrderSequence;
        }
        if (ch->results_received >= VoiceLimits::kMaxResultsPerSession) {
            terminate_channel_locked(*ch);
            return VoiceStatus::ResultLimitExceeded;
        }
        if (!is_safe_transcript_utf8(raw_text)) {
            return VoiceStatus::InvalidTranscriptText;
        }

        // Store only the newest bounded synthetic result, so the host may
        // verify exact data and freshness just before it presents a candidate.
        ch->latest_candidate_text=raw_text;
        ch->last_result_seq = result_seq;
        ++ch->results_received;

        out_candidate.instance_id = instance_id_;
        out_candidate.kind = handle.kind;
        out_candidate.session_seq = ch->active_seq;
        out_candidate.result_seq = result_seq;
        out_candidate.expires_at_ms = ch->deadline_at_ms;
        out_candidate.text = raw_text;
        out_candidate.direct_commit_allowed = false; // Candidate only, never direct commit
        return VoiceStatus::Ok;
    }

    bool candidate_is_current(const VirtualCandidate& candidate) const {
        if (candidate.direct_commit_allowed || !is_safe_transcript_utf8(candidate.text)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now=0;
        if (read_clock_locked(now)!=VoiceStatus::Ok || !has_host_context_ ||
            current_context_.screen_locked || !has_channel_permission_locked(candidate.kind)) return false;
        const ChannelState* ch=channel_locked(candidate.kind);
        return ch && ch->enabled && ch->configured && ch->state==SessionState::Active &&
            candidate.instance_id!=0 && candidate.instance_id==instance_id_ &&
            candidate.session_seq==ch->active_seq && candidate.result_seq!=0 &&
            candidate.result_seq==ch->last_result_seq && candidate.expires_at_ms==ch->deadline_at_ms &&
            now<candidate.expires_at_ms &&
            constant_time_equal_str(candidate.text,ch->latest_candidate_text);
    }

private:
    struct ChannelState {
        bool enabled = false;
        bool configured = false;
        SessionConfig config;
        SessionState state = SessionState::Idle;

        std::string pending_token_id;
        SessionConfig pending_config;
        HostContext pending_context;
        std::uint64_t pending_expires_at_ms = 0;
        bool pending_consumed = false;
        bool pending_revoked = false;
        std::string last_consumed_token_id;
        std::string last_revoked_token_id;
        std::string last_expired_token_id;
        std::string latest_candidate_text;

        bool capture_admitted = false;
        std::uint64_t active_seq = 0;
        std::string active_label;
        std::uint64_t started_at_ms = 0;
        std::uint64_t deadline_at_ms = 0;
        std::size_t frames_received = 0;
        std::size_t results_received = 0;
        std::uint64_t last_frame_seq = 0;
        std::uint64_t last_result_seq = 0;
        std::uint64_t accumulated_audio_ms = 0;
    };

    // Never wraps around; returns 0 if exhausted (model fails closed when instance_id_ == 0).
    static std::uint64_t allocate_instance_id() noexcept {
        static std::atomic<std::uint64_t> next_id{1};
        std::uint64_t cur = next_id.load(std::memory_order_relaxed);
        while (true) {
            if (cur == std::numeric_limits<std::uint64_t>::max()) {
                return 0;
            }
            if (next_id.compare_exchange_weak(cur, cur + 1, std::memory_order_relaxed)) {
                return cur;
            }
        }
    }

    static std::string make_token_id(std::uint64_t inst, SessionKind kind, std::uint64_t seq) {
        return "inst" + std::to_string(inst) +
               (kind == SessionKind::Asr ? "_asr_tok_" : "_live_tok_") +
               std::to_string(seq);
    }

    static std::string make_session_label(std::uint64_t inst, SessionKind kind, std::uint64_t seq) {
        return "inst" + std::to_string(inst) +
               (kind == SessionKind::Asr ? "_asr_sess_" : "_live_sess_") +
               std::to_string(seq);
    }

    bool has_channel_permission_locked(SessionKind kind) const noexcept {
        if (kind == SessionKind::Asr) return current_context_.asr_permission_granted;
        if (kind == SessionKind::Live) return current_context_.live_permission_granted;
        return false;
    }

    bool is_matching_active_handle_locked(const ChannelState& ch, const SessionHandle& h) const noexcept {
        return has_host_context_ && !current_context_.screen_locked &&
               ch.enabled && ch.configured && has_channel_permission_locked(h.kind) &&
               h.instance_id != 0 &&
               h.instance_id == instance_id_ &&
               ch.state == SessionState::Active &&
               h.session_seq == ch.active_seq &&
               constant_time_equal_str(h.session_label, ch.active_label);
    }

    ChannelState* channel_locked(SessionKind kind) noexcept {
        if (kind == SessionKind::Asr) return &asr_;
        if (kind == SessionKind::Live) return &live_;
        return nullptr;
    }

    const ChannelState* channel_locked(SessionKind kind) const noexcept {
        if (kind == SessionKind::Asr) return &asr_;
        if (kind == SessionKind::Live) return &live_;
        return nullptr;
    }

    void terminate_channel_locked(ChannelState& ch) const noexcept {
        ch.state=SessionState::Ended;
        if (!ch.pending_token_id.empty()) {
            ch.last_revoked_token_id.swap(ch.pending_token_id);
            ch.pending_revoked = true;
            ch.pending_token_id.clear();
        }
        ch.latest_candidate_text.clear();
        ch.active_seq = 0;
        ch.active_label.clear();
        ch.started_at_ms = 0;
        ch.deadline_at_ms = 0;
        ch.frames_received = 0;
        ch.results_received = 0;
        ch.last_frame_seq = 0;
        ch.last_result_seq = 0;
        ch.accumulated_audio_ms = 0;
        ch.state = SessionState::Ended;
    }

    static std::string_view normalized_model(std::string_view model)noexcept{
        if(model.substr(0,7)=="models/")model.remove_prefix(7);
        return model;
    }
    void revoke_settings_locked()const noexcept{
        settings_expires_=0;
        settings_model_.clear();
        asr_.enabled=false;live_.enabled=false;
        terminate_channel_locked(asr_);terminate_channel_locked(live_);
    }

    VoiceStatus read_clock_locked(std::uint64_t& out_now) const {
        const std::uint64_t now = clock_.now_ms();
        if ((settings_bound_&&!now)||(clock_initialized_ && now < last_now_ms_)) {
            if(settings_bound_)revoke_settings_locked();
            has_host_context_=false;
            terminate_channel_locked(asr_);
            terminate_channel_locked(live_);
            return VoiceStatus::ClockRollback;
        }
        clock_initialized_ = true;
        last_now_ms_ = now;
        if(settings_bound_&&settings_expires_&&now>=settings_expires_)revoke_settings_locked();
        const auto sweep=[&](ChannelState& ch) {
            if (ch.state==SessionState::AwaitingConfirmation && now>=ch.pending_expires_at_ms) {
                ch.last_expired_token_id.swap(ch.pending_token_id);
                ch.pending_token_id.clear();
                terminate_channel_locked(ch);
            } else if (ch.state==SessionState::Active && now>=ch.deadline_at_ms) {
                terminate_channel_locked(ch);
            }
        };
        sweep(asr_); sweep(live_);
        out_now = now;
        return VoiceStatus::Ok;
    }

    const IClock& clock_;
    const std::uint64_t instance_id_;
    const bool settings_bound_;
    std::uint64_t settings_source_=0,settings_generation_=0;
    mutable std::uint64_t settings_expires_=0;
    mutable std::string settings_model_;
    mutable std::mutex mutex_;
    mutable bool clock_initialized_ = false;
    mutable std::uint64_t last_now_ms_ = 0;
    mutable bool has_host_context_ = false;
    HostContext current_context_;
    std::uint64_t token_seq_ = 0;
    std::uint64_t session_seq_ = 0;
    mutable ChannelState asr_;
    mutable ChannelState live_;
};

} // namespace hagemi::voice_session
