#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace hagemi::voice_session {

class IClock {
public:
    virtual ~IClock() = default;
    virtual std::uint64_t now_ms() const noexcept = 0;
};

enum class SessionKind {
    Unspecified,
    Asr,
    Live,
};

enum class AudioEncoding {
    Unspecified,
    Pcm16Le,
};

enum class SessionState {
    Idle,
    AwaitingConfirmation,
    Active,
    Ended,
};

enum class VoiceStatus {
    Ok,
    FeatureDisabled,
    NotConfigured,
    HostContextMissing,
    PermissionDenied,
    ScreenLocked,
    SessionAlreadyActive,
    NoActiveSession,
    InvalidInput,
    UnknownKind,
    ConfirmationInvalid,
    ConfirmationAlreadyUsed,
    ConfirmationExpired,
    ConfirmationRevoked,
    ContextMismatch,
    ConfigMismatch,
    ClockRollback,
    StaleSessionResultDropped,
    OutOfOrderSequence,
    FrameLimitExceeded,
    ResultLimitExceeded,
    DurationExceeded,
    InvalidAudioFrame,
    InvalidTranscriptText,
    CapacityExceeded,
};

inline const char* voice_status_name(VoiceStatus s) {
    switch (s) {
        case VoiceStatus::Ok: return "ok";
        case VoiceStatus::FeatureDisabled: return "feature_disabled";
        case VoiceStatus::NotConfigured: return "not_configured";
        case VoiceStatus::HostContextMissing: return "host_context_missing";
        case VoiceStatus::PermissionDenied: return "permission_denied";
        case VoiceStatus::ScreenLocked: return "screen_locked";
        case VoiceStatus::SessionAlreadyActive: return "session_already_active";
        case VoiceStatus::NoActiveSession: return "no_active_session";
        case VoiceStatus::InvalidInput: return "invalid_input";
        case VoiceStatus::UnknownKind: return "unknown_kind";
        case VoiceStatus::ConfirmationInvalid: return "confirmation_invalid";
        case VoiceStatus::ConfirmationAlreadyUsed: return "confirmation_already_used";
        case VoiceStatus::ConfirmationExpired: return "confirmation_expired";
        case VoiceStatus::ConfirmationRevoked: return "confirmation_revoked";
        case VoiceStatus::ContextMismatch: return "context_mismatch";
        case VoiceStatus::ConfigMismatch: return "config_mismatch";
        case VoiceStatus::ClockRollback: return "clock_rollback";
        case VoiceStatus::StaleSessionResultDropped: return "stale_session_result_dropped";
        case VoiceStatus::OutOfOrderSequence: return "out_of_order_sequence";
        case VoiceStatus::FrameLimitExceeded: return "frame_limit_exceeded";
        case VoiceStatus::ResultLimitExceeded: return "result_limit_exceeded";
        case VoiceStatus::DurationExceeded: return "duration_exceeded";
        case VoiceStatus::InvalidAudioFrame: return "invalid_audio_frame";
        case VoiceStatus::InvalidTranscriptText: return "invalid_transcript_text";
        case VoiceStatus::CapacityExceeded: return "capacity_exceeded";
    }
    return "unknown";
}

struct VoiceLimits {
    static constexpr std::size_t kMaxIdLen = 64;
    static constexpr std::size_t kMaxLocaleLen = 32;
    static constexpr std::uint32_t kAllowedSampleRateHz = 16000;
    static constexpr std::uint16_t kAllowedChannels = 1;
    static constexpr std::uint16_t kAllowedBitsPerSample = 16;
    static constexpr std::size_t kMaxFrameBytes = 3200; // 100ms of 16kHz mono PCM16
    static constexpr std::size_t kMaxFramesPerSession = 128;
    static constexpr std::size_t kMaxResultsPerSession = 64;
    static constexpr std::uint64_t kMinDurationMs = 500;
    static constexpr std::uint64_t kMaxDurationMs = 60000;
    static constexpr std::uint64_t kMinConfirmTtlMs = 100;
    static constexpr std::uint64_t kMaxConfirmTtlMs = 15000;
    static constexpr std::size_t kMaxTranscriptBytes = 256;
    static constexpr std::size_t kMaxTranscriptCodepoints = 64;
};

// Trusted host context. Explicit per-channel permissions default to false (fail-closed).
struct HostContext {
    std::string session_id;
    std::string focus_id;
    std::uint64_t permission_epoch = 0;
    std::uint64_t revision = 0;
    bool screen_locked = false;
    bool asr_permission_granted = false;
    bool live_permission_granted = false;

    bool operator==(const HostContext& o) const noexcept {
        return session_id == o.session_id &&
               focus_id == o.focus_id &&
               permission_epoch == o.permission_epoch &&
               revision == o.revision &&
               screen_locked == o.screen_locked &&
               asr_permission_granted == o.asr_permission_granted &&
               live_permission_granted == o.live_permission_granted;
    }

    bool operator!=(const HostContext& o) const noexcept {
        return !(*this == o);
    }
};

struct SessionConfig {
    SessionKind kind = SessionKind::Unspecified;
    AudioEncoding encoding = AudioEncoding::Pcm16Le;
    std::uint32_t sample_rate_hz = VoiceLimits::kAllowedSampleRateHz;
    std::uint16_t channels = VoiceLimits::kAllowedChannels;
    std::uint16_t bits_per_sample = VoiceLimits::kAllowedBitsPerSample;
    std::string locale; // e.g., "zh-CN"
    std::uint64_t max_duration_ms = 30000;
    std::size_t max_frames = 64;
    std::uint64_t confirm_ttl_ms = 5000;

    bool operator==(const SessionConfig& o) const noexcept {
        return kind == o.kind &&
               encoding == o.encoding &&
               sample_rate_hz == o.sample_rate_hz &&
               channels == o.channels &&
               bits_per_sample == o.bits_per_sample &&
               locale == o.locale &&
               max_duration_ms == o.max_duration_ms &&
               max_frames == o.max_frames &&
               confirm_ttl_ms == o.confirm_ttl_ms;
    }

    bool operator!=(const SessionConfig& o) const noexcept {
        return !(*this == o);
    }
};

// Single-use in-memory confirmation bound tightly to instance, instance-scoped token_id,
// kind, config, host context, and expiry. NOT a cross-process cryptographic token.
struct SessionConfirmation {
    std::uint64_t instance_id = 0;
    std::string token_id;
    SessionKind kind = SessionKind::Unspecified;
    SessionConfig config;
    HostContext host_context;
    std::uint64_t expires_at_ms = 0;
};

struct ActiveIndicators {
    bool asr_active = false;
    bool live_active = false;
    bool mic_indicator_visible = false;
    bool live_indicator_visible = false;
};

struct SessionHandle {
    std::uint64_t instance_id = 0;
    SessionKind kind = SessionKind::Unspecified;
    std::uint64_t session_seq = 0;
    std::string session_label;
};

struct SyntheticAudioFrame {
    AudioEncoding encoding = AudioEncoding::Unspecified;
    std::uint32_t sample_rate_hz = 0;
    std::uint16_t channels = 0;
    std::uint16_t bits_per_sample = 0;
    std::size_t byte_len = 0; // Metadata only; no real microphone audio captured
};

// Virtual transcript output: ALWAYS candidate-only, NEVER direct commit to screen.
// Carries instance/kind/session/result metadata and expiry so host re-verifies validity before display.
struct VirtualCandidate {
    std::uint64_t instance_id = 0;
    SessionKind kind = SessionKind::Unspecified;
    std::uint64_t session_seq = 0;
    std::uint64_t result_seq = 0;
    std::uint64_t expires_at_ms = 0;
    std::string text;
    bool direct_commit_allowed = false;
};

// --- Validation helpers ---

inline bool is_valid_ascii_id(const std::string& s, std::size_t max_len) {
    if (s.empty() || s.size() > max_len) {
        return false;
    }
    for (unsigned char c : s) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ':' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool is_valid_host_context(const HostContext& ctx) {
    return is_valid_ascii_id(ctx.session_id, VoiceLimits::kMaxIdLen) &&
           is_valid_ascii_id(ctx.focus_id, VoiceLimits::kMaxIdLen);
}

inline bool is_valid_session_config(const SessionConfig& cfg) {
    if (cfg.kind != SessionKind::Asr && cfg.kind != SessionKind::Live) {
        return false;
    }
    if (cfg.encoding != AudioEncoding::Pcm16Le) {
        return false;
    }
    if (cfg.sample_rate_hz != VoiceLimits::kAllowedSampleRateHz ||
        cfg.channels != VoiceLimits::kAllowedChannels ||
        cfg.bits_per_sample != VoiceLimits::kAllowedBitsPerSample) {
        return false;
    }
    if (!is_valid_ascii_id(cfg.locale, VoiceLimits::kMaxLocaleLen)) {
        return false;
    }
    if (cfg.max_duration_ms < VoiceLimits::kMinDurationMs ||
        cfg.max_duration_ms > VoiceLimits::kMaxDurationMs) {
        return false;
    }
    if (cfg.max_frames == 0 || cfg.max_frames > VoiceLimits::kMaxFramesPerSession) {
        return false;
    }
    if (cfg.confirm_ttl_ms < VoiceLimits::kMinConfirmTtlMs ||
        cfg.confirm_ttl_ms > VoiceLimits::kMaxConfirmTtlMs) {
        return false;
    }
    return true;
}

inline bool is_unicode_noncharacter(std::uint32_t cp) noexcept {
    if (cp >= 0xFDD0u && cp <= 0xFDEFu) return true;
    return (cp & 0xFFFFu) >= 0xFFFEu;
}

inline bool is_disallowed_control_or_invisible(std::uint32_t cp) noexcept {
    if (cp < 0x20u || cp == 0x7Fu) return true;               // ASCII controls
    if (cp >= 0x80u && cp <= 0x9Fu) return true;              // C1 controls
    if (cp == 0x00ADu) return true;                           // Soft hyphen
    if (cp == 0x034Fu) return true;                           // Combining grapheme joiner (CGJ)
    if (cp == 0x061Cu) return true;                           // Arabic letter mark
    if (cp == 0x115Fu || cp == 0x1160u) return true;          // Hangul fillers
    if (cp == 0x17B4u || cp == 0x17B5u) return true;          // Khmer inherent vowels
    if (cp == 0x180Eu) return true;                           // Mongolian vowel separator
    if (cp >= 0x200Bu && cp <= 0x200Fu) return true;          // ZWSP/ZWNJ/ZWJ/LRM/RLM
    if (cp >= 0x2028u && cp <= 0x202Eu) return true;          // Line/para sep & BiDi controls
    if (cp >= 0x2060u && cp <= 0x206Fu) return true;          // Word joiner, invisible ops, BiDi isolates
    if (cp == 0x3164u || cp == 0xFFA0u) return true;          // Hangul / halfwidth fillers
    if (cp >= 0xFE00u && cp <= 0xFE0Fu) return true;          // Variation selectors
    if (cp == 0xFEFFu) return true;                           // BOM / ZWNBSP
    if (cp >= 0xFFF9u && cp <= 0xFFFBu) return true;          // Interlinear annotation controls
    if ((cp>=0x180Bu && cp<=0x180Fu) || (cp>=0x1BCA0u && cp<=0x1BCA3u) ||
        (cp>=0x1D173u && cp<=0x1D17Au) || (cp>=0xE0000u && cp<=0xE0FFFu)) return true;
    if (is_unicode_noncharacter(cp)) return true;             // Unicode noncharacters
    return false;
}

inline bool is_whitespace_codepoint(std::uint32_t cp) noexcept {
    if (cp == 0x20u || cp == 0x00A0u || cp == 0x1680u || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u) {
        return true;
    }
    return (cp >= 0x2000u && cp <= 0x200Au);
}

inline bool is_safe_transcript_utf8(const std::string& input) {
    if (input.empty() || input.size() > VoiceLimits::kMaxTranscriptBytes) {
        return false;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
    const std::size_t len = input.size();
    std::size_t codepoints = 0;
    bool has_visible = false;

    for (std::size_t i = 0; i < len;) {
        const unsigned char b0 = bytes[i];
        std::uint32_t cp = 0;
        std::size_t clen = 0;

        if (b0 < 0x80u) {
            cp = b0;
            clen = 1;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            if ((b1 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x1Fu)) << 6) |
                 static_cast<std::uint32_t>(b1 & 0x3Fu);
            if (cp < 0x80u) return false;
            clen = 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            clen = 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= len) return false;
            const unsigned char b1 = bytes[i + 1];
            const unsigned char b2 = bytes[i + 2];
            const unsigned char b3 = bytes[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<std::uint32_t>(b0 & 0x07u)) << 18) |
                 ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 12) |
                 ((static_cast<std::uint32_t>(b2 & 0x3Fu)) << 6) |
                 static_cast<std::uint32_t>(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            clen = 4;
        } else {
            return false;
        }

        if (is_disallowed_control_or_invisible(cp)) {
            return false;
        }
        if (!is_whitespace_codepoint(cp)) {
            has_visible = true;
        }
        ++codepoints;
        if (codepoints > VoiceLimits::kMaxTranscriptCodepoints) {
            return false;
        }
        i += clen;
    }

    return has_visible;
}

inline bool constant_time_equal_str(const std::string& a, const std::string& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0u;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(static_cast<unsigned char>(a[i]) ^
                                           static_cast<unsigned char>(b[i]));
    }
    return diff == 0u;
}

} // namespace hagemi::voice_session
