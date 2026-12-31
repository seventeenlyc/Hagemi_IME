#pragma once
#include "offline_live_session.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace hagemi::live_runtime {

// Mirrors Windows WebSocket receive buffer categories, without depending
// on a socket or WinHTTP. Gemini JSON is parsed identically whether the
// trusted transport reports UTF-8 text or binary JSON bytes.
enum class ReceiveKind { TextFragment, TextFinal, BinaryFragment, BinaryFinal, Close, Fault };
inline constexpr std::size_t kMaxReceiveFragments = 32;
inline constexpr std::uint64_t kMaxPartialMessageMs = 2000;

// One ordered backend driver per confirmed socket/session, never reused or
// automatically reconnected. Only complete bounded messages reach the codec.
// This class does not initiate sockets, timers, a microphone or audio device;
// owner invokes tick() on a monotonic backend timer and physically aborts I/O
// on terminal result. All calls are serialized by that owner thread.
class LiveReceiveFramer {
public:
    LiveReceiveFramer(OfflineLiveSession& session, vs::SessionHandle socket_session,
                      const vs::IClock& clock)
        : session_(session), bound_(std::move(socket_session)), clock_(clock) {}
    LiveReceiveFramer(const LiveReceiveFramer&) = delete;
    LiveReceiveFramer& operator=(const LiveReceiveFramer&) = delete;
    ~LiveReceiveFramer() noexcept {
        try { if (!terminal_) (void)close(); }
        catch (...) {}
        ph::wipe_string(buffer_);
    }

    // The generation is the trusted transport's observation when the first
    // fragment arrived. Subsequent receive completions cannot retag the
    // already-started message to the newer turn. No provider-supplied stamp.
    LiveStatus receive(ReceiveKind kind, std::uint64_t observed_generation, std::string_view bytes) {
        if (terminal_) return LiveStatus::Stale;
        if (kind == ReceiveKind::Close || kind == ReceiveKind::Fault) return close();
        if (kind != ReceiveKind::TextFragment && kind != ReceiveKind::TextFinal &&
            kind != ReceiveKind::BinaryFragment && kind != ReceiveKind::BinaryFinal)
            return reject(LiveStatus::Rejected);
        if (tick() == LiveStatus::Closed) return LiveStatus::Closed;
        const bool text = kind == ReceiveKind::TextFragment || kind == ReceiveKind::TextFinal;
        const bool final = kind == ReceiveKind::TextFinal || kind == ReceiveKind::BinaryFinal;
        if (!partial_) {
            partial_ = true; text_ = text; generation_ = observed_generation;
            started_ms_ = clock_.now_ms(); fragments_ = 0;
        } else if (text != text_) {
            return reject(LiveStatus::Rejected);
        }
        // Reject unbounded caller buffers before inspecting any payload bytes.
        if (++fragments_ > kMaxReceiveFragments ||
            bytes.size() > kMaxJsonBytes-buffer_.size())
            return reject(LiveStatus::OverBudget);
        if (bytes.find('\0') != std::string_view::npos)
            return reject(LiveStatus::Rejected);
        try { if (!bytes.empty()) buffer_.append(bytes.data(),bytes.size()); }
        catch (...) { return reject(LiveStatus::Rejected); }
        if (!final) return LiveStatus::Ok;
        if (buffer_.empty()) return reject(LiveStatus::Rejected);
        const auto generation = generation_;
        // Revoke partial state even when the codec throws or rejects.
        LiveStatus result = LiveStatus::Rejected;
        try { result = session_.server_message(bound_, generation, buffer_); }
        catch (...) { return reject(LiveStatus::Rejected); }
        clear();
        if (result == LiveStatus::Closed || result == LiveStatus::Rejected ||
            result == LiveStatus::OverBudget || result == LiveStatus::OutOfOrder) {
            (void)close();
            return result;
        }
        // Stale old-turn complete message may be dropped without closing a
        // newer turn. A terminal callback remains explicitly socket-bound.
        return result;
    }

    LiveStatus tick() {
        if (terminal_) return LiveStatus::Closed;
        // Idle or incomplete transport must also stop on local expiry,
        // permission loss, focus switch or replacement. No traffic needed.
        if (!session_.transport_current(bound_)) {
            (void)close(); return LiveStatus::Closed;
        }
        if (partial_) {
            const auto now = clock_.now_ms();
            if (now < started_ms_ || now - started_ms_ >= kMaxPartialMessageMs) {
                (void)close(); return LiveStatus::Closed;
            }
        }
        return LiveStatus::Ok;
    }

    LiveStatus close() {
        if (terminal_) return LiveStatus::Stale;
        terminal_ = true;
        clear();
        return session_.transport_closed(bound_);
    }

private:
    void clear() noexcept {
        ph::wipe_string(buffer_);
        partial_=false; text_=false; fragments_=0; started_ms_=generation_=0;
    }
    LiveStatus reject(LiveStatus result) {
        (void)close();
        return result;
    }
    OfflineLiveSession& session_;
    const vs::SessionHandle bound_;
    const vs::IClock& clock_;
    std::string buffer_;
    bool terminal_=false,partial_=false,text_=false;
    std::size_t fragments_=0;
    std::uint64_t started_ms_=0,generation_=0;
};
} // namespace hagemi::live_runtime
