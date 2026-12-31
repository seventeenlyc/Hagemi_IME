#include "windows_wasapi_capture.hpp"
#ifdef _WIN32
#include <cstring>

namespace hagemi::voice_capture {
namespace {
template<class T> void release(T*& p) noexcept {
    if (p) { p->Release(); p = nullptr; }
}
}

WindowsWasapiCapture::WindowsWasapiCapture() noexcept
    : cancel_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

WindowsWasapiCapture::~WindowsWasapiCapture() noexcept {
    // Owner-thread lifetime contract: no read/open concurrent with destruction.
    close();
    if (cancel_event_) CloseHandle(cancel_event_);
}
bool WindowsWasapiCapture::cancelled() const noexcept {
    return !cancel_event_ || WaitForSingleObject(cancel_event_, 0) != WAIT_TIMEOUT;
}
void WindowsWasapiCapture::interrupt() noexcept {
    // Only signal the permanent event; never stop/release a COM client from
    // the cancelling thread. The owner will immediately wake from its wait.
    if (cancel_event_) (void)SetEvent(cancel_event_);
}
bool WindowsWasapiCapture::open() {
    if (attempted_) return false;
    attempted_ = true;
    if (!kReviewedHardwareCaptureEnabled || cancelled()) return false;
    owner_ = GetCurrentThreadId();
    if (!open_impl() || cancelled()) {
        close();
        return false;
    }
    return true;
}

bool WindowsWasapiCapture::open_impl() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return false;
    com_initialized_ = true;
    if (cancelled() || FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
            CLSCTX_INPROC_SERVER, __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&enumerator_))) || !enumerator_) return false;
    if (cancelled() || FAILED(enumerator_->GetDefaultAudioEndpoint(eCapture, eCommunications, &endpoint_))
            || !endpoint_) return false;
    if (cancelled() || FAILED(endpoint_->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER,
            nullptr, reinterpret_cast<void**>(&client_))) || !client_) return false;

    // Request exact 16 kHz mono PCM16 from shared-mode Windows conversion.
    // Do not accept a different negotiated format or open an exclusive device.
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nSamplesPerSec = vs::VoiceLimits::kAllowedSampleRateHz;
    format.nChannels = vs::VoiceLimits::kAllowedChannels;
    format.wBitsPerSample = vs::VoiceLimits::kAllowedBitsPerSample;
    format.nBlockAlign = 2;
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                        AUDCLNT_STREAMFLAGS_NOPERSIST;
    if (cancelled() || FAILED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
            1000000, 0, &format, nullptr))) return false;
    audio_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!audio_event_ || cancelled() || FAILED(client_->SetEventHandle(audio_event_))) return false;
    if (FAILED(client_->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture_)))
            || !capture_ || cancelled()) return false;
    if (FAILED(client_->Start())) return false;
    started_ = true;
    return !cancelled();
}

ReadStatus WindowsWasapiCapture::read_packet(PcmFrame& frame) {
    UINT32 packets = 0;
    if (FAILED(capture_->GetNextPacketSize(&packets))) return ReadStatus::Fault;
    if (!packets) return ReadStatus::Timeout;
    BYTE* data = nullptr;
    UINT32 frames = 0;
    DWORD flags = 0;
    const auto hr = capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
    if (hr == AUDCLNT_S_BUFFER_EMPTY) return ReadStatus::Timeout;
    if (FAILED(hr)) return ReadStatus::Fault;
    // Always release precisely the packet acquired, including rejected data.
    // A first-packet discontinuity just denotes the start; later gaps mean
    // corrupt/missing capture and terminate rather than silently splice.
    constexpr DWORD known = AUDCLNT_BUFFERFLAGS_SILENT |
                            AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY |
                            AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR;
    const bool initial = first_packet_;
    first_packet_ = false;
    const bool valid = frames != 0 && frames <= kFrameCapacity / 2 &&
        !(flags & ~known) && (initial || !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) &&
        ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || data != nullptr);
    if (valid && !cancelled()) {
        const auto size = static_cast<std::size_t>(frames) * 2;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
            std::memset(frame.writable_data(), 0, size);
        else
            std::memcpy(frame.writable_data(), data, size);
        (void)frame.set_size(size);
    }
    if (FAILED(capture_->ReleaseBuffer(frames))) { frame.clear(); return ReadStatus::Fault; }
    if (cancelled()) { frame.clear(); return ReadStatus::Cancelled; }
    if (!valid || !frame.size()) { frame.clear(); return ReadStatus::Fault; }
    return ReadStatus::Frame;
}

ReadStatus WindowsWasapiCapture::read(PcmFrame& frame, std::uint32_t wait_ms) {
    frame.clear();
    if (!started_ || GetCurrentThreadId() != owner_ || !wait_ms || wait_ms > kReadWaitMs)
        return ReadStatus::Fault;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        if (cancelled()) return ReadStatus::Cancelled;
        const auto packet = read_packet(frame);
        if (packet != ReadStatus::Timeout) return packet;
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= wait_ms) return ReadStatus::Timeout;
        const HANDLE handles[] = {cancel_event_, audio_event_};
        const auto wait = WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(wait_ms - elapsed));
        if (wait == WAIT_OBJECT_0) return ReadStatus::Cancelled;
        if (wait == WAIT_TIMEOUT) return ReadStatus::Timeout;
        if (wait != WAIT_OBJECT_0 + 1) return ReadStatus::Fault;
    }
}
void WindowsWasapiCapture::close() noexcept {
    // This contract is deliberately owner-thread only; COM refs, event
    // lifetime and CoUninitialize cannot be handed to another thread.
    if (owner_ && GetCurrentThreadId() != owner_) return;
    if (started_) { (void)client_->Stop(); started_ = false; }
    release(capture_);
    release(client_);
    release(endpoint_);
    release(enumerator_);
    if (audio_event_) { CloseHandle(audio_event_); audio_event_ = nullptr; }
    if (com_initialized_) { CoUninitialize(); com_initialized_ = false; }
    owner_ = 0;
}
} // namespace hagemi::voice_capture
#endif
