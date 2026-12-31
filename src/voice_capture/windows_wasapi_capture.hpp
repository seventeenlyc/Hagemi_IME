#pragma once
#include "pcm_capture_lease.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

namespace hagemi::voice_capture {

// The physical capture adapter is deliberately locked OFF in this slice.
// Source and Windows linkage are exercised, not live device APIs. A later,
// independently authorized product integration must change this gate only
// after testing real device cancellation and explicit consent end-to-end.
inline constexpr bool kReviewedHardwareCaptureEnabled = false;

class WindowsWasapiCapture final : public ICaptureDevice {
public:
    WindowsWasapiCapture() noexcept;
    ~WindowsWasapiCapture() noexcept override;
    WindowsWasapiCapture(const WindowsWasapiCapture&) = delete;
    WindowsWasapiCapture& operator=(const WindowsWasapiCapture&) = delete;
    bool open() override;
    ReadStatus read(PcmFrame& frame, std::uint32_t wait_ms) override;
    void interrupt() noexcept override;
    void close() noexcept override;
private:
    bool open_impl();
    bool cancelled() const noexcept;
    ReadStatus read_packet(PcmFrame& frame);
    HANDLE cancel_event_ = nullptr, audio_event_ = nullptr;
    DWORD owner_ = 0;
    bool com_initialized_ = false, started_ = false, first_packet_ = true, attempted_ = false;
    IMMDeviceEnumerator* enumerator_ = nullptr;
    IMMDevice* endpoint_ = nullptr;
    IAudioClient* client_ = nullptr;
    IAudioCaptureClient* capture_ = nullptr;
};

} // namespace hagemi::voice_capture
#endif
