#include "HagemiNativePreview.hpp"
#include "HagemiTsfScopeGuard.hpp"
#include <filesystem>
#include <algorithm>
#include <cwchar>
#include <vector>

namespace {
// Do not enable in arbitrary host applications. This trial is limited to a
// dedicated synthetic test app, and no network/credential provider exists.
bool test_host_enabled() {
    wchar_t flag[4]{};
    if (GetEnvironmentVariableW(L"HAGEMI_LOCAL_MOCK_PREVIEW", flag, 4) != 1 ||
        flag[0] != L'1') return false;
    wchar_t path[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, 32768);
    if (!n || n >= 32768) return false;
    return _wcsicmp(std::filesystem::path(path).filename().c_str(),
                    L"HagemiPreviewTestHost.exe") == 0;
}


std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty() || value.size() > 256) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                       static_cast<int>(value.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(n, L' ');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                           static_cast<int>(value.size()), out.data(), n) != n) return {};
    return out;
}
}

void HagemiNativePreview::activate(HINSTANCE dll_instance) noexcept {
    deactivate();
    try {
        if (!test_host_enabled()) return;
        wchar_t path[32768]{};
        DWORD n = GetModuleFileNameW(dll_instance, path, 32768);
        if (!n || n >= 32768) return;
        // Fixed, app-relative executable. Never search arbitrary PATH.
        auto exe = std::filesystem::path(path).parent_path() / L"hagemi_worker.exe";
        if (!std::filesystem::is_regular_file(exe)) return;
        worker_ = std::make_unique<hagemi::ipc::WindowsWorkerClient>(std::move(exe));
    } catch (...) { worker_.reset(); }
}

void HagemiNativePreview::cancel() noexcept {
    if (worker_) worker_->cancel();
    preedit_.clear();
    preview_.clear();
    ++epoch_;
    sent_ = false;
}

void HagemiNativePreview::deactivate() noexcept {
    cancel();
    // Join only on TSF activation/deactivation/teardown, not in key handling.
    worker_.reset();
}

void HagemiNativePreview::update(ITfContext* context, ITfThreadMgr* manager,
                                  TfEditCookie cookie, weasel::Context& response,
                                  bool composing, bool committed) noexcept {
    if (!worker_) return;
    try {
        if (!composing || committed || !test_host_enabled() ||
            !hagemi::native::current_chat_context(context, manager, cookie) || response.cinfo.candies.empty()) {
            cancel();
            return;
        }
        // Only ASCII lowercase composing pinyin, never committed text, host
        // document, clipboard, password, account metadata, or surrounding text.
        const auto& preedit = response.preedit.str;
        if (preedit.empty() || preedit.size() > 64 ||
            !std::all_of(preedit.begin(), preedit.end(),
                         [](wchar_t c) { return c >= L'a' && c <= L'z'; })) {
            cancel();
            return;
        }
        std::string pinyin(preedit.begin(), preedit.end());
        if (preedit_ != pinyin) {
            cancel();
            preedit_ = std::move(pinyin);
            ++seq_;
        }
        if (!sent_) {
            sent_ = worker_->try_submit(seq_, epoch_, preedit_,
                                       {false, false, false, true}, true);
        }
        if (auto result = worker_->try_take()) {
            if (result->seq == seq_ && result->epoch == epoch_ && !result->candidates.empty())
                preview_ = utf8_to_wide(result->candidates.front());
        }
        if (!preview_.empty()) {
            // Preview only. Do not alter the native candidate list, indices,
            // selection, or host commit behavior. Rendering happens on a
            // subsequent matching edit response; no synchronous Worker wait.
            if (response.cinfo.comments.size() < response.cinfo.candies.size())
                response.cinfo.comments.resize(response.cinfo.candies.size());
            auto& comment = response.cinfo.comments.front().str;
            if (!comment.empty()) comment += L" ";
            comment += L"[AI preview] " + preview_;
        }
    } catch (...) { cancel(); }
}
