#pragma once

#include "voice_session_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hagemi::voice_runtime {

enum class RuntimeStatus {
    Ok = 0,
    NoActiveSession,
    ServiceUnavailable,
    SourceOpenFailed,
    SourceReadFailed,
    SourceExhausted,
    TranscriberOpenFailed,
    TranscriberFailed,
    ByteBudgetExceeded,
    FrameRejected,
    ResultRejected,
    StaleDropped,
    CandidateNotFound,
    CandidateExpired,
    CandidateAlreadySelected,
    InvalidState,
    InternalError,
    OperationInFlight,
};

inline const char* runtime_status_name(RuntimeStatus s) noexcept {
    switch (s) {
        case RuntimeStatus::Ok: return "ok";
        case RuntimeStatus::NoActiveSession: return "no_active_session";
        case RuntimeStatus::ServiceUnavailable: return "service_unavailable";
        case RuntimeStatus::SourceOpenFailed: return "source_open_failed";
        case RuntimeStatus::SourceReadFailed: return "source_read_failed";
        case RuntimeStatus::SourceExhausted: return "source_exhausted";
        case RuntimeStatus::TranscriberOpenFailed: return "transcriber_open_failed";
        case RuntimeStatus::TranscriberFailed: return "transcriber_failed";
        case RuntimeStatus::ByteBudgetExceeded: return "byte_budget_exceeded";
        case RuntimeStatus::FrameRejected: return "frame_rejected";
        case RuntimeStatus::ResultRejected: return "result_rejected";
        case RuntimeStatus::StaleDropped: return "stale_dropped";
        case RuntimeStatus::CandidateNotFound: return "candidate_not_found";
        case RuntimeStatus::CandidateExpired: return "candidate_expired";
        case RuntimeStatus::CandidateAlreadySelected: return "candidate_already_selected";
        case RuntimeStatus::InvalidState: return "invalid_state";
        case RuntimeStatus::InternalError: return "internal_error";
        case RuntimeStatus::OperationInFlight: return "operation_in_flight";
    }
    return "internal_error";
}

struct RuntimeLimits {
    static constexpr std::size_t kMaxFrameBytes =
        hagemi::voice_session::VoiceLimits::kMaxFrameBytes;
    static constexpr std::size_t kMaxFramesPerSession =
        hagemi::voice_session::VoiceLimits::kMaxFramesPerSession;
    static constexpr std::size_t kMaxTotalBytesPerSession =
        kMaxFrameBytes * kMaxFramesPerSession;
    static constexpr std::size_t kMaxBufferedCandidates =
        hagemi::voice_session::VoiceLimits::kMaxResultsPerSession;
};

// Synthetic PCM16LE audio chunk (strictly in-memory, NO real microphone capture).
struct SyntheticPcmChunk {
    hagemi::voice_session::AudioEncoding encoding =
        hagemi::voice_session::AudioEncoding::Pcm16Le;
    std::uint32_t sample_rate_hz =
        hagemi::voice_session::VoiceLimits::kAllowedSampleRateHz;
    std::uint16_t channels =
        hagemi::voice_session::VoiceLimits::kAllowedChannels;
    std::uint16_t bits_per_sample =
        hagemi::voice_session::VoiceLimits::kAllowedBitsPerSample;
    std::vector<std::uint8_t> pcm_bytes;

    hagemi::voice_session::SyntheticAudioFrame to_frame_metadata() const noexcept {
        hagemi::voice_session::SyntheticAudioFrame f;
        f.encoding = encoding;
        f.sample_rate_hz = sample_rate_hz;
        f.channels = channels;
        f.bits_per_sample = bits_per_sample;
        f.byte_len = pcm_bytes.size();
        return f;
    }
};

// Injected synthetic PCM16 input source interface.
// close() MUST be idempotent and noexcept. All callbacks are serialized by
// the coordinator; cancellation invalidates logical state immediately but
// defers close until an in-flight callback returns. There is no physical
// interrupt contract here: never adapt these fixtures directly to real I/O.
class ISyntheticAudioSource {
public:
    virtual ~ISyntheticAudioSource() = default;

    virtual bool open(const hagemi::voice_session::SessionHandle& handle,
                      const hagemi::voice_session::SessionConfig& config) = 0;

    // Returns Ok with populated chunk, SourceExhausted when stream ends, or SourceReadFailed.
    virtual RuntimeStatus read_next_chunk(SyntheticPcmChunk& out_chunk) = 0;

    virtual void close() noexcept = 0;
};

// Injected virtual transcription service interface (NO real network/ASR calls).
// close() MUST be idempotent and noexcept. All callbacks are serialized by
// the coordinator; cancellation invalidates logical state immediately but
// defers close until an in-flight callback returns. There is no physical
// interrupt contract here: never adapt these fixtures directly to real I/O.
class IVirtualTranscriber {
public:
    virtual ~IVirtualTranscriber() = default;

    virtual bool open(const hagemi::voice_session::SessionHandle& handle,
                      const hagemi::voice_session::SessionConfig& config) = 0;

    // Feeds one synthetic chunk. If out_has_candidate is true, out_text holds a virtual candidate.
    virtual RuntimeStatus feed_chunk(const hagemi::voice_session::SessionHandle& handle,
                                     std::uint64_t frame_seq,
                                     const SyntheticPcmChunk& chunk,
                                     bool& out_has_candidate,
                                     std::string& out_text) = 0;

    virtual void close() noexcept = 0;
};

// Candidate-only entry buffered inside the active session (direct commit is ALWAYS false).
struct RuntimeCandidateEntry {
    hagemi::voice_session::VirtualCandidate candidate;
    bool selected = false;
};

struct RuntimeOpResult {
    RuntimeStatus status = RuntimeStatus::Ok;
    hagemi::voice_session::VoiceStatus session_status =
        hagemi::voice_session::VoiceStatus::Ok;
    std::string_view status_code = "ok";

    bool ok() const noexcept { return status == RuntimeStatus::Ok; }

    static RuntimeOpResult make(RuntimeStatus rs,
                                hagemi::voice_session::VoiceStatus vs =
                                    hagemi::voice_session::VoiceStatus::Ok) noexcept {
        RuntimeOpResult r;
        r.status = rs;
        r.session_status = vs;
        r.status_code = runtime_status_name(rs);
        return r;
    }
};

struct PlainTextInputResult {
    bool accepted = true;
    std::string text;
};

}  // namespace hagemi::voice_runtime