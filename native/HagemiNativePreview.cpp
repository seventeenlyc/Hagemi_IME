#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "HagemiNativePreview.hpp"
#include "HagemiTsfScopeGuard.hpp"
#include "ai_shelf/session.hpp"
#include "ipc/product_association/native_preview_expiry.hpp"
#include <filesystem>
#include <algorithm>
#include <cwchar>
#include <vector>
#include <cstring>
#include <shellapi.h>
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
#include "ipc/product_association/native_synthetic_session.hpp"
#include "ipc/product_association/windows_native_fixture_pipe.hpp"
#pragma comment(lib, "Shell32.lib")
#endif

namespace {
bool env_is(const wchar_t* key,const wchar_t* expected) {
    wchar_t value[128]{};
    const auto size=GetEnvironmentVariableW(key,value,128);
    return size && size<128 && wcscmp(value,expected)==0;
}
bool modern_requested() {
    return env_is(L"HAGEMI_NATIVE_ASSOCIATION_HOST",L"1");
}
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
bool modern_hosted() {
    return modern_requested() && env_is(L"HAGEMI_SYNTHETIC_E2E",L"1") &&
           env_is(L"RUNNER_ENVIRONMENT",L"github-hosted") &&
           env_is(L"GITHUB_ACTIONS",L"true") &&
           env_is(L"GITHUB_REPOSITORY",L"seventeenlyc/Hagemi_IME");
}
// Positive evidence for the dedicated fixture only, never a general browser
// or application privacy classifier. Secure/unknown desktops are refused.
bool exact_fixture_command() {
    int argc=0;
    auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(!argv)return false;
    const bool ok=argc==2&&(wcscmp(argv[1],L"--e2e-smoke")==0||
        wcscmp(argv[1],L"--selection-smoke")==0||wcscmp(argv[1],L"--hotkey-smoke")==0);
    LocalFree(argv);
    return ok;
}
bool fixture_desktop_allows() {
    HWND fg=GetForegroundWindow(),focused=GetFocus();
    DWORD pid=0;
    wchar_t cls[32]{};
    if(!fg || !focused || !GetWindowThreadProcessId(fg,&pid) || pid!=GetCurrentProcessId() ||
       !GetClassNameW(focused,cls,32) || _wcsicmp(cls,L"Edit")!=0)return false;
    auto input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if(!input)return false;
    wchar_t input_name[64]{},thread_name[64]{};
    DWORD needed=0;
    const bool ok=GetUserObjectInformationW(input,UOI_NAME,input_name,sizeof(input_name),&needed) &&
       GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,
                                 thread_name,sizeof(thread_name),&needed) &&
       wcscmp(input_name,L"Default")==0&&wcscmp(thread_name,L"Default")==0;
    CloseDesktop(input);
    return ok;
}
#endif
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



}

#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
struct HagemiNativePreview::ModernFixture final {
    struct Clock final : hagemi::ipc::product_association::IFocusClock {
        std::uint64_t now_ms() const noexcept override {return GetTickCount64();}
    } clock;
    struct Root {
        std::filesystem::path path;
        explicit Root(const std::filesystem::path& parent) {
            for(unsigned i=0;i<32;++i) {
                const auto candidate=parent/(L"hagemi-native-association-"+std::to_wstring(GetCurrentProcessId())+
                    L"-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(i));
                std::error_code ec;
                if(std::filesystem::create_directory(candidate,ec)){path=candidate;return;}
            }
            throw std::runtime_error("fixture directory unavailable");
        }
        ~Root() {
            std::error_code ec;
            std::filesystem::remove(path/"settings.cfg",ec);
            std::filesystem::remove(path,ec);
        }
    } root;
    std::shared_ptr<hagemi::ipc::product_association::native_fixture_pipe::Transport> transport;
    hagemi::ipc::product_association::NativeSyntheticSession session;
    bool faulted=false;
    explicit ModernFixture(const std::filesystem::path& parent)
        :root(parent),transport(std::make_shared<hagemi::ipc::product_association::native_fixture_pipe::Transport>(parent/L"hagemi_worker.exe")),
         session(root.path,clock,transport){}
    bool observe(std::uint64_t epoch,std::uint64_t sequence) {
        return !faulted && modern_hosted() &&
            session.observe(fixture_desktop_allows(),epoch,sequence);
    }
    void cancel() noexcept {
        try{session.cancel();}catch(...){faulted=true;}
    }
};
#endif

void HagemiE2eTrace(const char* stage) noexcept {
    try {
        wchar_t flag[32]{};
        if (!test_host_enabled() ||
            GetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",flag,32)!=1 || flag[0]!=L'1' ||
            GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT",flag,32)!=13 ||
            wcscmp(flag,L"github-hosted")!=0) return;
        // No payload or host content is ever included in this file.
        wchar_t path[32768]{};
        const DWORD n=GetModuleFileNameW(nullptr,path,32768);
        if (!n || n>=32768) return;
        const auto trace=std::filesystem::path(path).parent_path()/L"hagemi_e2e_bridge.trace";
        HANDLE f=CreateFileW(trace.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,
                             nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(f==INVALID_HANDLE_VALUE) return;
        DWORD num=0;
        WriteFile(f,stage,static_cast<DWORD>(std::strlen(stage)),&num,nullptr);
        WriteFile(f,"\n",1,&num,nullptr);
        CloseHandle(f);
    } catch (...) {}
}

void HagemiNativePreview::activate(HINSTANCE dll_instance) noexcept {
    deactivate();
    try {
        if (!test_host_enabled()) return;
        wchar_t path[32768]{};
        DWORD n = GetModuleFileNameW(dll_instance, path, 32768);
        if (!n || n >= 32768) return;
        // The additional path is compile-time absent in production builds.
        // Explicit modern fixture requests never fall through to the old
        // per-request subprocess when unavailable or rejected.
        if(modern_requested()) {
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
            if(!modern_hosted()||!exact_fixture_command())return;
            modern_=std::make_shared<ModernFixture>(std::filesystem::path(path).parent_path());
            HagemiE2eTrace("modern native association host activated");
            HagemiE2eTrace("bridge activated");
#endif
            return;
        }
        // Fixed, app-relative executable. Never search arbitrary PATH.
        auto exe = std::filesystem::path(path).parent_path() / L"hagemi_worker.exe";
        if (!std::filesystem::is_regular_file(exe)) return;
        worker_ = std::make_unique<hagemi::ipc::WindowsWorkerClient>(std::move(exe));
        HagemiE2eTrace("bridge activated");
    } catch (...) { worker_.reset();modern_.reset(); }
}

void HagemiNativePreview::cancel() noexcept {
    if (worker_) worker_->cancel();
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
    if(modern_) {
        modern_->cancel();
        if(!modern_->faulted&&!preview_.empty())
            HagemiE2eTrace("modern native association authority revoked");
    }
#endif
    if (!preview_.empty()) HagemiE2eTrace("bridge cancelled visible result");
    preedit_.clear();
    preview_.clear();
    expires_ = 0;
    ++epoch_;
    sent_ = false;
}

void HagemiNativePreview::deactivate() noexcept {
    cancel();
    // Join only on TSF activation/deactivation/teardown, not in key handling.
    worker_.reset();
    modern_.reset();
}

void HagemiNativePreview::update(ITfContext* context, ITfThreadMgr* manager,
                                  TfEditCookie cookie, weasel::Context& response,
                                  bool composing, bool committed) noexcept {
    response.hagemi_shelf.clear();
    response.hagemi_shelf_expires = 0;
    if (!active()) return;
    try {
        if (!composing || committed || !test_host_enabled()) {
            HagemiE2eTrace("preview not composing or already committed");
            cancel(); return;
        }
        using D=hagemi::native::ChatScopeDecision;
        const auto decision=hagemi::native::chat_context_decision(context,manager,cookie);
        if(decision!=D::Allowed) {
            switch(decision) {
                case D::FocusDenied: HagemiE2eTrace("preview focus gate denied"); break;
                case D::NoContext: HagemiE2eTrace("preview no context"); break;
                case D::NoDocument: HagemiE2eTrace("preview no active document"); break;
                case D::NoActiveContext: HagemiE2eTrace("preview no active context"); break;
                case D::ContextMismatch: HagemiE2eTrace("preview context identity mismatch"); break;
                case D::SelectionUnavailable: HagemiE2eTrace("preview selection unavailable"); break;
                case D::AppPropertyUnavailable: HagemiE2eTrace("preview app scope property unavailable"); break;
                case D::ScopeValueUnavailable: HagemiE2eTrace("preview scope value unavailable"); break;
                case D::ScopeInterfaceUnavailable: HagemiE2eTrace("preview scope interface unavailable"); break;
                case D::ScopeListUnavailable: HagemiE2eTrace("preview scope list unavailable"); break;
                case D::NonChatScope: HagemiE2eTrace("preview non-chat scope denied"); break;
                default: break;
            }
            cancel(); return;
        }
        HagemiE2eTrace("preview actual edit lock chat allowed");
        if(response.cinfo.candies.empty()) {
            HagemiE2eTrace("preview native candidate list empty"); cancel(); return;
        }
        // Only ASCII lowercase composing pinyin, never committed text, host
        // document, clipboard, password, account metadata, or surrounding text.
        const auto& preedit = response.preedit.str;
        if (preedit.empty() || preedit.size() > 64 ||
            !std::all_of(preedit.begin(), preedit.end(),
                         [](wchar_t c) { return c >= L'a' && c <= L'z'; })) {
            HagemiE2eTrace(preedit.empty() ? "preview preedit empty" : "preview preedit not bounded ASCII pinyin");
            // For hosted synthetic diagnostics only, recognize known display
            // shapes without ever logging preedit text.
            if(preedit.find(L'\u2038')!=std::wstring::npos)
                HagemiE2eTrace("preview detected Rime soft cursor marker");
            cancel(); return;
        }
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
        if(modern_&&preedit!=L"n"&&preedit!=L"ni"){cancel();return;}
#endif
        std::string pinyin(preedit.begin(), preedit.end());
        HagemiE2eTrace(pinyin=="ni" ? "preview matched expected ni" : "preview other bounded pinyin");
        if (preedit_ != pinyin) {
            cancel();
            preedit_ = std::move(pinyin);
            ++seq_;
        }
        const auto now = GetTickCount64();
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
        if(modern_&&!modern_->observe(epoch_,seq_)){cancel();return;}
#endif
        if (!sent_) {
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
            if(modern_)sent_=modern_->session.submit(preedit_);
            else
#endif
            sent_ = worker_->try_submit(seq_, epoch_, preedit_,
                                       {false, false, false, true}, true);
            if (sent_) { expires_ = (modern_ ? GetTickCount64() : now) + 500; HagemiE2eTrace("worker request submitted"); }
            else HagemiE2eTrace("worker submit busy or rejected");
        }
        if (hagemi::ipc::product_association::expire_native_preview(
                sent_,static_cast<bool>(modern_),now,expires_,preview_,
                [this]{worker_->cancel();},[this]{cancel();})) return;
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
        if(modern_&&!preview_.empty()) {
            std::vector<std::string> refreshed;
            std::uint64_t deadline=0;
            if(!modern_->session.poll(refreshed,deadline)||refreshed!=preview_||deadline!=expires_) {
                cancel();return;
            }
        }
#endif
        if (!preview_.empty() && GetTickCount64() < expires_) {
            // Local-only independent visual shelf, never mutate native
            // comments/indices/selection or host commit. Still preview-only.
            response.hagemi_shelf = preview_;
            response.hagemi_shelf_expires = expires_;
        }
    } catch (...) { cancel(); }
}


bool HagemiNativePreview::pending() const noexcept {
    return active() && sent_ && preview_.empty() && GetTickCount64() < expires_;
}

bool HagemiNativePreview::poll(ITfContext* context, ITfThreadMgr* manager,
                               TfEditCookie cookie, weasel::Context& response) noexcept {
    try {
        if (!pending() || !test_host_enabled() ||
            !hagemi::native::current_chat_context(context,manager,cookie) ||
            response.cinfo.candies.empty() ||
            response.preedit.str.size()!=preedit_.size() ||
            !std::equal(response.preedit.str.begin(),response.preedit.str.end(),preedit_.begin())) {
            cancel(); return false;
        }
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
        if(modern_) {
            std::vector<std::string> candidates;
            std::uint64_t deadline=0;
            if(!modern_->observe(epoch_,seq_)){cancel();return false;}
            if(!modern_->session.poll(candidates,deadline))return false;
            // Use the authority's actual shorter deadline, never extend the
            // UI's original host lifetime using the reply receipt time.
            if(deadline>expires_||deadline<=GetTickCount64()||
               candidates.empty()||candidates.size()>3||
               !std::all_of(candidates.begin(),candidates.end(),hagemi::shelf::safe_candidate)) {
                cancel();return false;
            }
            expires_=deadline;
            preview_=std::move(candidates);
            if(!modern_->transport->completed()){cancel();return false;}
            HagemiE2eTrace("modern native association authenticated child completed");
            HagemiE2eTrace("modern native association display lease");
        } else
#endif
        {
            auto result=worker_->try_take();
            if (!result) return false;
            if(result->seq!=seq_ || result->epoch!=epoch_ ||
               GetTickCount64()>=expires_ || result->candidates.empty() ||
               result->candidates.size()>3 ||
               !std::all_of(result->candidates.begin(),result->candidates.end(),hagemi::shelf::safe_candidate)) {
                cancel(); return false;
            }
            preview_=std::move(result->candidates);
        }
        response.hagemi_shelf=preview_;
        response.hagemi_shelf_expires=expires_;
        HagemiE2eTrace("worker result handled by independent read-lock timer");
        if(preedit_=="ni" && preview_.size()==2 &&
           preview_[0]=="\xe4\xbd\xa0\xe5\xa5\xbd\xe5\x91\x80")
            HagemiE2eTrace("worker expected ni result");
        else HagemiE2eTrace("worker other valid result");
        return true;
    } catch (...) { cancel(); return false; }
}


bool HagemiNativePreview::take_selection(ITfContext* context,ITfThreadMgr* manager,TfEditCookie cookie,
    const weasel::Context& displayed,std::size_t index,const std::string& expected,
    std::uint64_t expiry,std::wstring& text) noexcept {
    text.clear();
    try {
        // Explicit mock shelf action only; never convert a native candidate or
        // accept an expired, differently displayed or unauthorized row.
        if (!active() || !test_host_enabled() ||
            !hagemi::native::current_chat_context(context,manager,cookie) ||
            displayed.cinfo.candies.empty() || expiry!=expires_ ||
            expiry!=displayed.hagemi_shelf_expires || GetTickCount64()>=expiry ||
            displayed.preedit.str.size()!=preedit_.size() ||
            !std::equal(displayed.preedit.str.begin(),displayed.preedit.str.end(),preedit_.begin()) ||
            displayed.hagemi_shelf!=preview_ || index>=preview_.size() ||
            preview_[index]!=expected || !hagemi::shelf::safe_candidate(expected)) {
            if(modern_)cancel();
            return false;
        }
#ifdef HAGEMI_NATIVE_ASSOCIATION_FIXTURE
        if(modern_) {
            std::string selected;
            if(!modern_->observe(epoch_,seq_)||!modern_->session.consume(index,expected,selected)) {
                cancel();return false;
            }
            hagemi::provider_http::wipe_string(selected);
            HagemiE2eTrace("modern native association selection consumed under edit lock");
        }
#endif
        int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,expected.data(),
                                  static_cast<int>(expected.size()),nullptr,0);
        if(n<=0 || n>256) {cancel();return false;}
        std::wstring converted(n,L' ');
        if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,expected.data(),
              static_cast<int>(expected.size()),converted.data(),n)!=n) {cancel();return false;}
        // Consume before any document mutation. No retry/replay even if a
        // later native operation fails.
        cancel();
        text=std::move(converted);
        return true;
    } catch (...) { cancel(); return false; }
}
