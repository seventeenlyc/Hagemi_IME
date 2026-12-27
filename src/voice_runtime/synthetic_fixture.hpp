#pragma once

#include "voice_runtime_types.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace hagemi::voice_runtime::fixture {

class FakeClock final : public hagemi::voice_session::IClock {
public:
    std::uint64_t ms = 1000U;
    std::uint64_t now_ms() const noexcept override { return ms; }
    void advance(std::uint64_t delta) noexcept { ms += delta; }
};

// Strictly synthetic in-memory PCM16LE chunk generator (NO real microphone).
class SyntheticPcm16Source final : public ISyntheticAudioSource {
public:
    std::size_t total_chunks_to_emit = 3U;
    std::size_t bytes_per_chunk = 1600U;  // 50ms at 16kHz mono PCM16
    bool fail_open = false;
    bool throw_on_open = false;
    bool fail_read_at = false;
    std::size_t fail_read_index = 0U;

    int open_count = 0;
    int close_count = 0;
    std::size_t emitted = 0U;
    hagemi::voice_session::SessionHandle last_handle;
    FakeClock* advance_clock_on_open = nullptr;
    std::uint64_t advance_ms = 0U;

    bool open(const hagemi::voice_session::SessionHandle& handle,
              const hagemi::voice_session::SessionConfig& /*config*/) override {
        ++open_count;
        last_handle=handle;
        if(advance_clock_on_open) advance_clock_on_open->advance(advance_ms);
        if (throw_on_open) {
            throw std::runtime_error("synthetic source open throw");
        }
        if (fail_open) {
            return false;
        }
        emitted = 0U;
        return true;
    }

    RuntimeStatus read_next_chunk(SyntheticPcmChunk& out_chunk) override {
        if (fail_read_at && emitted == fail_read_index) {
            return RuntimeStatus::SourceReadFailed;
        }
        if (emitted >= total_chunks_to_emit) {
            return RuntimeStatus::SourceExhausted;
        }
        out_chunk = SyntheticPcmChunk{};
        out_chunk.pcm_bytes.assign(bytes_per_chunk, static_cast<std::uint8_t>(emitted + 1U));
        ++emitted;
        return RuntimeStatus::Ok;
    }

    void close() noexcept override {
        ++close_count;
    }
};

// Strictly virtual in-memory transcriber (NO real network, keys, or ASR model).
class FakeVirtualTranscriber final : public IVirtualTranscriber {
public:
    std::vector<std::string> canned_candidates = {"你好", "你好世界"};
    bool fail_open = false;
    bool throw_on_open = false;
    bool fail_feed = false;
    bool throw_on_feed = false;

    int open_count = 0;
    int close_count = 0;
    std::size_t fed_count = 0U;

    bool open(const hagemi::voice_session::SessionHandle& /*handle*/,
              const hagemi::voice_session::SessionConfig& /*config*/) override {
        ++open_count;
        if (throw_on_open) {
            throw std::runtime_error("synthetic transcriber open throw");
        }
        if (fail_open) {
            return false;
        }
        fed_count = 0U;
        return true;
    }

    RuntimeStatus feed_chunk(const hagemi::voice_session::SessionHandle& /*handle*/,
                             std::uint64_t /*frame_seq*/,
                             const SyntheticPcmChunk& /*chunk*/,
                             bool& out_has_candidate,
                             std::string& out_text) override {
        out_has_candidate = false;
        out_text.clear();
        if (throw_on_feed) {
            throw 42;
        }
        if (fail_feed) {
            return RuntimeStatus::TranscriberFailed;
        }
        if (fed_count < canned_candidates.size()) {
            out_has_candidate = true;
            out_text = canned_candidates[fed_count];
        }
        ++fed_count;
        return RuntimeStatus::Ok;
    }

    void close() noexcept override {
        ++close_count;
    }
};

}  // namespace hagemi::voice_runtime::fixture