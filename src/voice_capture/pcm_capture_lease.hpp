#pragma once
#include "voice_session/voice_session_model.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace hagemi::voice_capture {
namespace vs = hagemi::voice_session;

inline constexpr std::size_t kFrameCapacity = vs::VoiceLimits::kMaxFrameBytes;
inline constexpr std::size_t kAsrCaptureBytes = 160000; // five seconds, batch contract
inline constexpr std::size_t kMaxCaptureBytes = kFrameCapacity * vs::VoiceLimits::kMaxFramesPerSession;
inline constexpr std::uint32_t kReadWaitMs = 100;

enum class ReadStatus { Frame, Timeout, Cancelled, Fault };

// Backend-only transient PCM; never logged or persisted. No implicit copies.
// Destruction and all rejected/empty reads erase the entire owned buffer.
class PcmFrame {
public:
    PcmFrame() = default;
    ~PcmFrame() noexcept { clear(); }
    PcmFrame(const PcmFrame&) = delete;
    PcmFrame& operator=(const PcmFrame&) = delete;
    void clear() noexcept {
        volatile std::uint8_t* p = bytes_.data();
        for (std::size_t i = 0; i < bytes_.size(); ++i) p[i] = 0;
        size_ = 0;
    }
    std::uint8_t* writable_data() noexcept { return bytes_.data(); }
    const std::uint8_t* data() const noexcept { return bytes_.data(); }
    std::size_t size() const noexcept { return size_; }
    bool set_size(std::size_t n) noexcept {
        if (!n || n > bytes_.size() || n % 2) { clear(); return false; }
        size_ = n;
        return true;
    }
private:
    std::array<std::uint8_t, kFrameCapacity> bytes_{};
    std::size_t size_ = 0;
};

// New physical-device boundary; deliberately NOT the old synthetic source.
// Owner thread serializes open/read/close. interrupt() is safe concurrently,
// permanently wakes or prevents a pending read; close() is idempotent.
// Backend must not reenter this lease or hold caller memory after read().
class ICaptureDevice {
public:
    virtual ~ICaptureDevice() = default;
    virtual bool open() = 0; // always exact PCM16LE 16 kHz mono
    virtual ReadStatus read(PcmFrame& frame, std::uint32_t wait_ms) = 0;
    virtual void interrupt() noexcept = 0;
    virtual void close() noexcept = 0;
};

enum class CaptureStatus { Ready, Frame, Timeout, Denied, Cancelled, Exhausted, Fault };

// One arbiter per trusted voice backend, shared between ASR and Live. Keep
// it for the entire backend lifetime. A second lease cannot open the same
// microphone until the first owner has completed physical cleanup.
class CaptureArbiter {
public:
    CaptureArbiter() = default;
    CaptureArbiter(const CaptureArbiter&) = delete;
    CaptureArbiter& operator=(const CaptureArbiter&) = delete;
private:
    friend class PcmCaptureLease;
    bool acquire() noexcept {
        bool expected = false;
        return busy_.compare_exchange_strong(expected, true, std::memory_order_acq_rel);
    }
    void release() noexcept { busy_.store(false, std::memory_order_release); }
    std::atomic<bool> busy_{false};
};

// One-shot owning adapter used only on a dedicated backend thread. The
// trusted coordinator starts the exact VoiceSessionModel session before
// constructing this lease; this never manufactures consent or a session.
// User selection/result ownership remains with that coordinator. Capture
// completion closes only the device, retaining the model for transcription;
// failure or explicit cancellation stops only the exact admitted session.
class PcmCaptureLease {
public:
    PcmCaptureLease(vs::VoiceSessionModel& model, vs::SessionHandle handle,
                    ICaptureDevice& device, CaptureArbiter& arbiter, bool explicit_device_permission = false,
                    std::size_t byte_budget = kAsrCaptureBytes)
        : model_(model), handle_(std::move(handle)), device_(device), arbiter_(arbiter),
          explicit_permission_(explicit_device_permission), budget_(byte_budget) {}
    PcmCaptureLease(const PcmCaptureLease&) = delete;
    PcmCaptureLease& operator=(const PcmCaptureLease&) = delete;
    ~PcmCaptureLease() noexcept { if (attempted_ && !finished_) abort_owner(); }

    CaptureStatus start() noexcept {
        if (attempted_ || finished_ || !explicit_permission_ || budget_ == 0 ||
            budget_ % 2 || budget_ > kMaxCaptureBytes ||
            (handle_.kind == vs::SessionKind::Asr && budget_ > kAsrCaptureBytes) ||
            (handle_.kind != vs::SessionKind::Asr && handle_.kind != vs::SessionKind::Live))
            return CaptureStatus::Denied;
        if (!current() || !arbiter_.acquire()) return CaptureStatus::Denied;
        owns_arbiter_ = true;
        // The device arbiter is only physical ownership. The model permanently
        // consumes this exact confirmation's capture grant before any open.
        // A busy device or stale/forged handle does not consume a new grant.
        bool granted = false;
        try { granted = model_.try_admit_capture(handle_); } catch (...) {}
        if (!granted) {
            arbiter_.release(); owns_arbiter_ = false;
            return CaptureStatus::Denied;
        }
        attempted_ = true;
        admitted_.store(true, std::memory_order_release);
        if (!current()) { abort_owner(); return CaptureStatus::Cancelled; }
        device_attempted_ = true;
        backend_active_.store(true, std::memory_order_release);
        if (!current()) { abort_owner(); return CaptureStatus::Cancelled; }
        try {
            if (!device_.open()) {
                const auto out = current() ? CaptureStatus::Fault : CaptureStatus::Cancelled;
                abort_owner(); return out;
            }
        } catch (...) { abort_owner(); return CaptureStatus::Fault; }
        if (!current()) { abort_owner(); return CaptureStatus::Cancelled; }
        active_ = true;
        return CaptureStatus::Ready;
    }

    CaptureStatus next(PcmFrame& out) noexcept {
        out.clear();
        if (!active_) return finished_ ? CaptureStatus::Exhausted : CaptureStatus::Denied;
        if (!current()) { abort_owner(); return CaptureStatus::Cancelled; }
        if (received_ == budget_ || frames_ == vs::VoiceLimits::kMaxFramesPerSession) {
            finish_capture(); return CaptureStatus::Exhausted;
        }
        ReadStatus r = ReadStatus::Fault;
        try { r = device_.read(out, kReadWaitMs); }
        catch (...) { r = ReadStatus::Fault; }
        if (!current() || r == ReadStatus::Cancelled) {
            out.clear(); abort_owner(); return CaptureStatus::Cancelled;
        }
        if (r == ReadStatus::Timeout) {
            out.clear(); return CaptureStatus::Timeout;
        }
        if (r != ReadStatus::Frame || !out.size() || out.size() % 2 ||
            out.size() > kFrameCapacity || out.size() > budget_ - received_) {
            out.clear(); abort_owner(); return CaptureStatus::Fault;
        }
        ++frames_;
        received_ += out.size();
        // A result is a local transient frame only, not authorization to send.
        // The consuming runtime must recheck handle and ingest metadata under
        // its own exact generation/session gate before any provider operation.
        return CaptureStatus::Frame;
    }

    // May be called from a different thread. Logical revocation is immediate;
    // device interruption wakes read. COM activation/open may not be
    // interruptible; the owner still closes it when it returns.
    void cancel() noexcept {
        cancelled_.store(true, std::memory_order_release);
        if (admitted_.load(std::memory_order_acquire)) {
            revoke();
            if (backend_active_.load(std::memory_order_acquire)) device_.interrupt();
        }
    }

    // Owner thread only. Called after the final capture frame; does not
    // revoke the existing session which is still needed for ASR/Live output.
    void finish_capture() noexcept {
        if (!active_ || finished_) return;
        active_ = false;
        finished_ = true;
        close_device();
    }

    const vs::SessionHandle& handle() const noexcept { return handle_; }

private:
    bool current() const noexcept {
        if (cancelled_.load(std::memory_order_acquire)) return false;
        try { return model_.session_is_current(handle_); } catch (...) { return false; }
    }
    void revoke() noexcept {
        try { (void)model_.stop_session_if_current(handle_); } catch (...) {}
    }
    void abort_owner() noexcept {
        if (finished_) return;
        cancelled_.store(true, std::memory_order_release);
        revoke();
        active_ = false;
        finished_ = true;
        close_device();
    }
    void close_device() noexcept {
        if (device_attempted_) device_.close(); // even partial open must close exactly once
        backend_active_.store(false, std::memory_order_release);
        if (owns_arbiter_) { arbiter_.release(); owns_arbiter_ = false; }
    }
    vs::VoiceSessionModel& model_;
    const vs::SessionHandle handle_;
    ICaptureDevice& device_;
    CaptureArbiter& arbiter_;
    const bool explicit_permission_;
    const std::size_t budget_;
    std::atomic<bool> admitted_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> backend_active_{false};
    bool attempted_ = false, device_attempted_ = false, owns_arbiter_ = false, active_ = false, finished_ = false;
    std::size_t received_ = 0, frames_ = 0;
};
} // namespace hagemi::voice_capture
