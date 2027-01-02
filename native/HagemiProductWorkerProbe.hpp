#pragma once
#include <string_view>

namespace hagemi::native_worker_probe {

// The diagnostic is deliberately a one-shot, zero-input backend operation.
// It must never fall through into ordinary Weasel initialization when a
// reserved argument is malformed or accompanied by any other operation.
enum class Mode { NormalServer, Status, Reject };

inline constexpr std::wstring_view kOption = L"--hagemi-ai-worker-status";

inline wchar_t ascii_lower(wchar_t c) noexcept {
    return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

inline bool reserved_prefix(std::wstring_view value) noexcept {
    if (value.size() < kOption.size()) return false;
    for (std::size_t i = 0; i < kOption.size(); ++i)
        if (ascii_lower(value[i]) != kOption[i]) return false;
    return true;
}

inline Mode classify(int count, const wchar_t* const* values) noexcept {
    if (count < 1 || !values || !values[0]) return Mode::Reject;
    for (int i = 1; i < count; ++i) {
        if (!values[i]) return Mode::Reject;
        const std::wstring_view value(values[i]);
        if (reserved_prefix(value))
            return count == 2 && i == 1 && value.size() == kOption.size()
                ? Mode::Status : Mode::Reject;
    }
    return Mode::NormalServer;
}

} // namespace hagemi::native_worker_probe

// Defined in a separate non-PCH translation unit so the upstream Win8.1
// target macros remain unchanged; the product worker requires Windows 10+.
int HagemiProductWorkerStatus() noexcept;


// Owns only the ordinary, successfully started server's OFF-only control
// lifecycle. Construct immediately before the message loop and destroy
// after it returns. No settings/image/pipe I/O runs on the caller thread.
class HagemiProductWorkerLifecycle final {
public:
    explicit HagemiProductWorkerLifecycle(bool runtime_ready) noexcept;
    ~HagemiProductWorkerLifecycle() noexcept;
    HagemiProductWorkerLifecycle(const HagemiProductWorkerLifecycle&) = delete;
    HagemiProductWorkerLifecycle& operator=(const HagemiProductWorkerLifecycle&) = delete;
private:
    struct Impl;
    Impl* impl_ = nullptr;
};
