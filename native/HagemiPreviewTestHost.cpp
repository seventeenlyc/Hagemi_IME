#include "HagemiProductIdentity.hpp"
// Synthetic UI solely for isolated TSF acceptance. Do not type real secrets.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <inputscope.h>
#include <objbase.h>
#include <cwchar>
#include <shellapi.h>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <cstdio>
#include "HagemiTsfScopeGuard.hpp"

namespace {
HWND chat{}, password{};
bool smoke_mode = false;
bool e2e_mode = false;
bool selection_mode = false;
bool hotkey_mode = false;
bool offline_mode = false;
void trace(const char* stage) {
    if (!smoke_mode) return;
    HANDLE file = CreateFileW(offline_mode ? L"hagemi_installed_offline.trace" : (e2e_mode ? L"hagemi_e2e_host.trace" : L"hagemi_scope_smoke.trace"), FILE_APPEND_DATA, FILE_SHARE_READ,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, stage, static_cast<DWORD>(std::strlen(stage)), &written, nullptr);
    WriteFile(file, "\n", 1, &written, nullptr);
    CloseHandle(file);
}
// The Windows SDK does not ship msctf.lib on every runner. Resolve the
// documented API from the system DLL, never from the application search path.
using SetInputScopeFn = HRESULT (WINAPI*)(HWND, InputScope);
SetInputScopeFn set_input_scope = nullptr;
void clear_scopes() {
    if (IsWindow(chat)) set_input_scope(chat, IS_DEFAULT);
    if (IsWindow(password)) set_input_scope(password, IS_DEFAULT);
}
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CREATE) {
        CreateWindowW(L"STATIC", L"Synthetic chat scope (type ni / nihao / ai only)",
                      WS_CHILD | WS_VISIBLE, 12, 12, 450, 22, hwnd, nullptr, nullptr, nullptr);
        chat = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                              12, 40, 450, 26, hwnd, nullptr, nullptr, nullptr);
        CreateWindowW(L"STATIC", L"Synthetic password scope (AI must remain disabled)",
                      WS_CHILD | WS_VISIBLE, 12, 82, 450, 22, hwnd, nullptr, nullptr, nullptr);
        password = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                                  12, 108, 450, 26, hwnd, nullptr, nullptr, nullptr);
        if (!chat || !password) return -1;
        if (FAILED(set_input_scope(chat, IS_CHAT)) || FAILED(set_input_scope(password, IS_PASSWORD))) {
            if (!smoke_mode) MessageBoxW(hwnd, L"InputScope setup failed; preview must stay disabled.",
                        L"Hagemi test only", MB_ICONWARNING);
            clear_scopes();
            return -1;
        }
        SetFocus(chat);
        return 0;
    }
    if (msg == WM_CLOSE) {
        clear_scopes();
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        clear_scopes();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// A real sync read-lock probe on the focused Windows TSF context. No typing,
// no clipboard, no global key injection. A missing context is NOT a pass.
class ScopeProbe final : public ITfEditSession {
public:
    ScopeProbe(ITfContext* context, ITfThreadMgr* manager)
        : context_(context), manager_(manager) { context_->AddRef(); manager_->AddRef(); }
    ~ScopeProbe() { context_->Release(); manager_->Release(); }
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, __uuidof(ITfEditSession))) return E_NOINTERFACE;
        *out = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { const ULONG n = --refs_; if (!n) delete this; return n; }
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        allowed = hagemi::native::current_chat_context(context_, manager_, cookie);
        ran = true;
        return S_OK;
    }
    bool ran = false, allowed = false;
private:
    ULONG refs_ = 1;
    ITfContext* context_;
    ITfThreadMgr* manager_;
};

bool pump_and_probe(ITfThreadMgr* manager, TfClientId client, HWND target,
                    InputScope scope, bool expected) {
    SetFocus(target);
    if (GetFocus() != target) { trace("probe could not focus own control"); return false; }
    if (FAILED(set_input_scope(target, scope))) { trace("probe SetInputScope failed"); return false; }
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return false;
            TranslateMessage(&message); DispatchMessageW(&message);
        }
        if (GetFocus() != target) { trace("probe focus changed"); return false; }
        ITfDocumentMgr* document = nullptr;
        ITfContext* context = nullptr;
        if (manager->GetFocus(&document) == S_OK && document) {
            if (document->GetTop(&context) == S_OK && context) {
                auto* probe = new ScopeProbe(context, manager);
                HRESULT session = E_FAIL;
                const HRESULT hr = context->RequestEditSession(client, probe,
                    TF_ES_SYNC | TF_ES_READ, &session);
                const bool ran = hr == S_OK && session == S_OK && probe->ran;
                const bool allowed = probe->allowed;
                probe->Release();
                context->Release();
                document->Release();
                if (ran && allowed == expected) return true;
            } else {
                if (context) context->Release();
                document->Release();
            }
        } else if (document) document->Release();
        Sleep(50);
    }
    trace("probe read-lock result unavailable or unexpected");
    return false;
}

bool probe_password_style() {
    SetFocus(password);
    if (GetFocus() != password) { trace("password Edit focus unavailable"); return false; }
    if (!(GetWindowLongPtrW(password, GWL_STYLE) & ES_PASSWORD)) return false;
    // A real focused password Edit must be rejected even if the OS refuses
    // to provide a text store. This is the exact first-stage bridge gate.
    return !hagemi::native::focused_window_allows();
}
constexpr CLSID kWeaselClsid = hagemi::identity::kTextService;
constexpr GUID kWeaselProfile = hagemi::identity::kProfile;
bool hosted_e2e() {
    wchar_t value[32]{};
    wchar_t repo[128]{};
    return GetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",value,32)==1 && value[0]==L'1' &&
        GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT",value,32)==13 && wcscmp(value,L"github-hosted")==0 &&
        GetEnvironmentVariableW(L"GITHUB_ACTIONS",value,32)==4 && wcscmp(value,L"true")==0 &&
        GetEnvironmentVariableW(L"GITHUB_REPOSITORY",repo,128)>0 && wcscmp(repo,L"seventeenlyc/Hagemi_IME")==0;
}
bool hosted_offline() {
    wchar_t value[32]{},repo[128]{};
    if(GetEnvironmentVariableW(L"HAGEMI_HOSTED_OFFLINE_SMOKE",value,32)!=1||value[0]!=L'1'||
       GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT",value,32)!=13||wcscmp(value,L"github-hosted")!=0||
       GetEnvironmentVariableW(L"GITHUB_ACTIONS",value,32)!=4||wcscmp(value,L"true")!=0||
       GetEnvironmentVariableW(L"GITHUB_REPOSITORY",repo,128)==0||wcscmp(repo,L"seventeenlyc/Hagemi_IME")!=0)
        return false;
    if((GetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",value,32)==1&&value[0]==L'1')||
       (GetEnvironmentVariableW(L"HAGEMI_LOCAL_MOCK_PREVIEW",value,32)==1&&value[0]==L'1'))return false;
    HANDLE token=nullptr;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return false;
    TOKEN_ELEVATION elevation{};DWORD got=0;
    const bool not_elevated=GetTokenInformation(token,TokenElevation,&elevation,sizeof(elevation),&got)&&
                           got==sizeof(elevation)&&elevation.TokenIsElevated==0;
    alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE]{};DWORD size=sizeof(sid);
    BOOL admin=TRUE;
    const bool standard=CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,sid,&size)&&
        CheckTokenMembership(nullptr,sid,&admin)&&!admin;
    alignas(void*) BYTE integrity[256]{};
    const bool medium=GetTokenInformation(token,TokenIntegrityLevel,integrity,sizeof(integrity),&got)&&
                      got<=sizeof(integrity)&&got>=sizeof(TOKEN_MANDATORY_LABEL)&&[&]{
      const auto* label=reinterpret_cast<TOKEN_MANDATORY_LABEL*>(integrity);
      if(!IsValidSid(label->Label.Sid))return false;
      const auto count=*GetSidSubAuthorityCount(label->Label.Sid);
      if(!count)return false;
      const auto rid=*GetSidSubAuthority(label->Label.Sid,count-1);
      return rid>=SECURITY_MANDATORY_MEDIUM_RID&&rid<SECURITY_MANDATORY_HIGH_RID;
    }();
    CloseHandle(token);
    return not_elevated&&standard&&medium;
}
bool authorized_e2e(){return offline_mode?hosted_offline():hosted_e2e();}
std::string bridge_trace() {
    std::ifstream f("hagemi_e2e_bridge.trace",std::ios::binary);
    return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
}
bool pump(DWORD millis, HWND target) {
    const auto end=GetTickCount64()+millis;
    do {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.message==WM_QUIT) return false;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if(GetFocus()!=target) return false;
        Sleep(5);
    } while(GetTickCount64()<end);
    return true;
}
int run_e2e(HWND window, ITfThreadMgr* manager, TfClientId client) {
    if (!authorized_e2e() || GetForegroundWindow()!=window ||
        !pump_and_probe(manager,client,chat,IS_CHAT,true)) return 10;
    ITfInputProcessorProfileMgr* profiles=nullptr;
    if(FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles,nullptr,CLSCTX_INPROC_SERVER,
        __uuidof(ITfInputProcessorProfileMgr),reinterpret_cast<void**>(&profiles))) || !profiles) return 11;
    ITfInputProcessorProfiles* languages=nullptr;
    LANGID original_language=0;
    bool switched=false;
    if (SUCCEEDED(profiles->QueryInterface(__uuidof(ITfInputProcessorProfiles),reinterpret_cast<void**>(&languages))) && languages) {
        if (languages->GetCurrentLanguage(&original_language)==S_OK && original_language!=0x0804)
            switched=languages->ChangeCurrentLanguage(0x0804)==S_OK;
        trace(switched ? "test thread switched to Chinese input language" : "input language unchanged or switch unavailable");
    }
    const auto restore_language=[&]() {
        if (languages) {
            if (switched) languages->ChangeCurrentLanguage(original_language);
            languages->Release();
        }
    };
    // No system-wide/default profile change: enable for the disposable runner,
    // activate only for this process (Microsoft ITfInputProcessorProfileMgr API).
    const HRESULT activated=profiles->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR,0x0804,
        kWeaselClsid,kWeaselProfile,nullptr,TF_IPPMF_FORPROCESS|TF_IPPMF_ENABLEPROFILE);
    char log[96]{};
    std::snprintf(log,sizeof(log),"ActivateProfile HRESULT=0x%08lx",static_cast<unsigned long>(activated));
    trace(log);
    if(activated!=S_OK) { restore_language(); profiles->Release(); return 12; }
    const auto cleanup=[&]() {
        profiles->DeactivateProfile(TF_PROFILETYPE_INPUTPROCESSOR,0x0804,
            kWeaselClsid,kWeaselProfile,nullptr,TF_IPPMF_FORPROCESS);
        restore_language();
        profiles->Release();
    };
    ITfKeystrokeMgr* keys=nullptr;
    if(FAILED(manager->QueryInterface(__uuidof(ITfKeystrokeMgr),reinterpret_cast<void**>(&keys))) || !keys) {
        cleanup(); return 13;
    }
    if (!pump_and_probe(manager,client,chat,IS_CHAT,true)) {
        trace("post-activation chat read-lock unproven"); keys->Release(); cleanup(); return 14;
    }
    bool foreground=false;
    for (int i=0;i<20;++i) {
        CLSID fg{};
        if (!pump(50,chat)) break;
        const HRESULT hr=keys->GetForeground(&fg);
        if(hr==S_OK && IsEqualCLSID(fg,kWeaselClsid)) {foreground=true;break;}
    }
    trace(foreground ? "expected TSF keystroke sink is foreground" : "expected TSF keystroke sink not foreground");
    if (!foreground) { keys->Release(); cleanup(); return 14; }
    // The former fabricated LPARAM TestKeyDown call returned S_OK/eaten=0
    // before reaching the real service. Now test the Windows message path with
    // ONLY N/I and later Space in the explicitly authorized disposable hosted test desktop.
    // No user machine, clipboard, real text, or global hook is involved.
    auto own_foreground=[&]() {
        DWORD pid=0;
        DWORD edit_pid=0;CLSID current{};BOOL focused=FALSE;
        return authorized_e2e() && GetForegroundWindow()==window && GetFocus()==chat &&
            GetWindowThreadProcessId(window,&pid) && pid==GetCurrentProcessId() &&
            GetWindowThreadProcessId(chat,&edit_pid) && edit_pid==pid &&
            (!offline_mode||(manager->IsThreadFocus(&focused)==S_OK&&focused&&
                 keys->GetForeground(&current)==S_OK&&IsEqualCLSID(current,kWeaselClsid)));
    };
    const auto pump_keys=[&](DWORD duration) {
        const auto end=GetTickCount64()+duration;
        do {
            if(!own_foreground()) { trace("fixture foreground lost"); return false; }
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                if(msg.message==WM_QUIT) return false;
                if(msg.message==WM_KEYDOWN || msg.message==WM_KEYUP) {
                    if(msg.hwnd!=chat || (msg.wParam!='N' && msg.wParam!='I' && msg.wParam!=VK_SPACE && msg.wParam!=VK_PROCESSKEY)) {
                        trace("unexpected keyboard message in synthetic fixture"); return false;
                    }
                    // Normal TSF application message loop: dispatch the key
                    // only if the keystroke manager did not handle it.
                    const bool down=msg.message==WM_KEYDOWN;
                    BOOL eaten=FALSE;
                    HRESULT hr=down?keys->TestKeyDown(msg.wParam,msg.lParam,&eaten):
                                    keys->TestKeyUp(msg.wParam,msg.lParam,&eaten);
                    std::snprintf(log,sizeof(log),"OS keyboard %s TestKey HRESULT=0x%08lx eaten=%d",
                        down?"down":"up",static_cast<unsigned long>(hr),eaten);
                    trace(log);
                    if(hr==S_OK && eaten) {
                        eaten=FALSE;
                        hr=down?keys->KeyDown(msg.wParam,msg.lParam,&eaten):
                                keys->KeyUp(msg.wParam,msg.lParam,&eaten);
                        std::snprintf(log,sizeof(log),"OS keyboard %s Key HRESULT=0x%08lx eaten=%d",
                            down?"down":"up",static_cast<unsigned long>(hr),eaten);
                        trace(log);
                        if(hr==S_OK && eaten) continue;
                    }
                }
                TranslateMessage(&msg); DispatchMessageW(&msg);
            }
            Sleep(5);
        } while(GetTickCount64()<end);
        return own_foreground();
    };
    const auto press=[&](WORD vk,DWORD hold) {
        if(!own_foreground() || (vk!='N' && vk!='I' && vk!=VK_SPACE)) {trace("pre-key focus or TSF identity unproven");return false;}
        // Abort rather than modify any modifier or toggle state. Release the
        // exact synthetic key even if focus is lost after its down event.
        if ((GetAsyncKeyState(VK_SHIFT)&0x8000) || (GetAsyncKeyState(VK_CONTROL)&0x8000) ||
            (GetAsyncKeyState(VK_MENU)&0x8000) || (GetKeyState(VK_CAPITAL)&1)) {
            trace("unexpected modifier or CapsLock state"); return false;
        }
        INPUT event{}; event.type=INPUT_KEYBOARD; event.ki.wVk=vk;
        if(SendInput(1,&event,sizeof(INPUT))!=1) {trace("synthetic OS down unavailable"); return false;}
        const bool held=pump_keys(hold);
        event.ki.dwFlags=KEYEVENTF_KEYUP;
        if(SendInput(1,&event,sizeof(INPUT))!=1) {trace("synthetic OS key release unavailable"); return false;}
        return held && pump_keys(70);
    };
    const auto run_start=bridge_trace().size();
    if ((selection_mode || hotkey_mode || offline_mode) && GetWindowTextLengthW(chat)!=0) {
        trace("fresh selection fixture unexpectedly nonempty");
        keys->Release(); cleanup(); return 19;
    }
    BOOL tsfFocus=FALSE;
    const HRESULT focusHr=manager->IsThreadFocus(&tsfFocus);
    std::snprintf(log,sizeof(log),"IsThreadFocus HRESULT=0x%08lx focused=%d",static_cast<unsigned long>(focusHr),tsfFocus);
    trace(log);
    int result=0;
    if(offline_mode){
        bool stable=false;
        for(unsigned attempt=0;attempt<30;++attempt){
            if(GetForegroundWindow()!=window||GetFocus()!=chat)break;
            if(own_foreground()&&pump_keys(100)){stable=true;break;}
            if(!pump(100,chat))break;
        }
        if(!stable){trace("offline pre-key readiness did not stabilize");result=15;}
    }
    if (!result && !press('N',70)) result=15;
    if (!result && !press('I',170)) result=16;
    if(offline_mode) {
        if(!result&&(!own_foreground()||!press(VK_SPACE,70)||!own_foreground()))result=26;
        wchar_t typed[16]{};
        if(!result&&(GetWindowTextW(chat,typed,16)!=1||wcscmp(typed,L"你")!=0))result=27;
        if(!result&&(!own_foreground()||!press('N',70)||!press('I',100)||!press(VK_SPACE,70)||!own_foreground()))result=28;
        if(!result&&(GetWindowTextW(chat,typed,16)!=2||wcscmp(typed,L"你你")!=0))result=29;
        if(!result){
            SetFocus(password);
            if(GetFocus()!=password||own_foreground())result=30;
            else trace("Owned Edit focus loss refused before any key");
        }
        if(!result)trace("Actual installed offline TSF two native text commits, medium non-elevated token, no fixture AI PASS");
        keys->Release();cleanup();return result;
    }
    if (!result) {
        const auto observed=bridge_trace();
        const auto specific=observed.find("worker expected ni result",run_start);
        if(specific==std::string::npos ||
            observed.find("TSF async shelf published without keyboard event",specific)==std::string::npos ||
            observed.find("TSF candidate shelf actually presented",specific)==std::string::npos) result=17;
        else {
            wchar_t modern[4]{};
            if(GetEnvironmentVariableW(L"HAGEMI_NATIVE_ASSOCIATION_HOST",modern,4)==1&&modern[0]==L'1') {
                if(observed.find("modern native association display lease",run_start)==std::string::npos)result=17;
                else trace("native Rime ni -> timed association host -> TSF candidate D2D PASS");
            } else trace("native Rime ni -> real mock worker -> TSF candidate D2D PASS");
        }
    }
    if (!result && !selection_mode && !hotkey_mode) {
        const auto prior=bridge_trace().size();
        SetFocus(password);
        if(!pump(50,password) || hagemi::native::focused_window_allows()) result=18;
        const auto after=bridge_trace();
        if(after.find("bridge cancelled visible result",prior)==std::string::npos ||
           after.find("TSF candidate shelf cleared",prior)==std::string::npos ||
           after.find("TSF candidate shelf no longer visible",prior)==std::string::npos) result=18;
        if(!result) {
            wchar_t mode[4]{};
            if(GetEnvironmentVariableW(L"HAGEMI_NATIVE_ASSOCIATION_HOST",mode,4)==1&&mode[0]==L'1'&&
               after.find("modern native association authority revoked",prior)==std::string::npos)result=18;
        }
        if (!result) trace("synthetic password focus invalidated visible result PASS");
    }
    if (!result && selection_mode) {
        // Selection runs in a separate fresh process and fresh TSF text store.
        // The password focus cancellation is tested in the first process.
        // The initial ni result has already been validated above; no stale
        // traces from earlier processes count as selection evidence.
        const auto prior=bridge_trace().size();
        if(!own_foreground()) { trace("selection fixture lost chat focus before click"); result=19; }
        if(!result) {
            struct OwnedPanel { HWND hwnd=nullptr; unsigned count=0; } found;
            EnumThreadWindows(GetCurrentThreadId(),[](HWND hwnd,LPARAM opaque)->BOOL {
                auto& out=*reinterpret_cast<OwnedPanel*>(opaque);
                wchar_t cls[40]{}; DWORD pid=0;
                if(::IsWindowVisible(hwnd) && GetClassNameW(hwnd,cls,40) &&
                   wcscmp(cls,HAGEMI_PANEL_W)==0 && GetWindowThreadProcessId(hwnd,&pid) &&
                   pid==GetCurrentProcessId()) { out.hwnd=hwnd; ++out.count; }
                return TRUE;
            },reinterpret_cast<LPARAM>(&found));
            RECT rect{};
            if(found.count!=1 || !GetClientRect(found.hwnd,&rect) || !own_foreground()) {
                trace("selection fixture did not find exactly one visible owned panel"); result=20;
            }
            if(!result) {
                const UINT dpi=GetDpiForWindow(found.hwnd);
                const auto scale=[dpi](int p){return (p*static_cast<int>(dpi)+48)/96;};
                // The synthetic ni result has two fixed-size rows. Target
                // the center of the FIRST visible shelf row, not the native list.
                const int x=(rect.right-rect.left)/2;
                const int y=rect.bottom-scale(6)-scale(28)-scale(4)-scale(28)/2;
                if(dpi<96 || dpi>288 || x<0 || y<0 || x>=rect.right || y>=rect.bottom)
                    { trace("selection fixture row geometry unavailable"); result=20; }
                else {
                    trace("selection fixture sending explicit click to owned panel");
                    const LPARAM point=MAKELPARAM(x,y);
                    // Only the fixture's own in-process HWND; no global cursor
                    // movement or other application is ever targeted.
                    SendMessageW(found.hwnd,WM_LBUTTONDOWN,MK_LBUTTON,point);
                    if(!IsWindow(found.hwnd) || !own_foreground()) {
                        trace("selection fixture panel/focus changed before release"); result=20;
                    }
                    else SendMessageW(found.hwnd,WM_LBUTTONUP,0,point);
                    if(!result && !pump(50,chat)) result=21;
                    wchar_t after[32]{};
                    const auto evidence=bridge_trace();
                    const auto commit=evidence.find("TSF explicit AI row committed in one write lock",prior);
                    if(!result && commit==std::string::npos) {
                        trace("selection fixture write lock commit evidence absent"); result=21;
                    }
                    if(!result && (GetWindowTextW(chat,after,32)!=3 || wcscmp(after,L"\u4f60\u597d\u5440")!=0)) {
                        trace("selection fixture actual chat text did not match expected"); result=21;
                    }
                    if(!result) trace("explicit native AI row actual text commit PASS");
                    // Test a subsequent native composition with Space. The
                    // prior explicit AI commit must not leave Rime preedit or
                    // native numbered candidate selection in a stale state.
                    if(!result && (!press('N',70) || !press('I',80) || !press(VK_SPACE,50))) result=22;
                    wchar_t nativeAfter[32]{};
                    if(!result && (GetWindowTextW(chat,nativeAfter,32)!=4 ||
                        wcscmp(nativeAfter,L"\u4f60\u597d\u5440\u4f60")!=0)) result=22;
                    if(!result) trace("native Space selection after explicit AI row PASS");
                }
            }
        }
    }
    if(!result && hotkey_mode) {
        // Exercise the actual TSF preserved command API on the owned focused
        // chat context, without global key hooks or synthetic Alt sequences.
        const auto prior=bridge_trace().size();
        ITfDocumentMgr* doc=nullptr;
        ITfContext* context=nullptr;
        if(!own_foreground() || manager->GetFocus(&doc)!=S_OK || !doc ||
           doc->GetTop(&context)!=S_OK || !context) result=23;
        if(!result) {
            for(std::size_t i=0;i<3;++i) {
                BOOL registered=FALSE;
                const auto key=hagemi::native::hagemi_select_key(i);
                if(keys->IsPreservedKey(hagemi::native::kHagemiSelectKeyGuids[i],&key,&registered)!=S_OK ||
                   !registered) { trace("hotkey fixture Alt+1..3 binding unavailable"); result=23; break; }
            }
            if(!result) {
                // Fixture ni has two results; Alt+3 must not fall through to
                // an unrelated native candidate or authorize a missing row.
                BOOL eaten=FALSE;
                const HRESULT hr=keys->SimulatePreservedKey(context,hagemi::native::kHagemiSelectKeyGuids[2],&eaten);
                if(hr!=S_OK || eaten) result=23;
                else trace("TSF nonexistent AI row preserved-command refused PASS");
            }
        }
        if(!result) {
            BOOL eaten=FALSE;
            const HRESULT hr=keys->SimulatePreservedKey(context,hagemi::native::kHagemiSelectKeyGuids[0],&eaten);
            if(hr!=S_OK || !eaten || !pump(50,chat)) result=24;
            wchar_t actual[32]{};
            if(!result && (GetWindowTextW(chat,actual,32)!=3 || wcscmp(actual,L"\u4f60\u597d\u5440")!=0 ||
                bridge_trace().find("TSF preserved AI key committed current shelf",prior)==std::string::npos)) result=24;
            if(!result) trace("TSF Alt+1 preserved-command actual AI text commit PASS");
            eaten=FALSE;
            // No active AI shelf after commit; replay cannot insert again.
            if(!result) {
                keys->SimulatePreservedKey(context,hagemi::native::kHagemiSelectKeyGuids[0],&eaten);
                if(eaten || GetWindowTextW(chat,actual,32)!=3 ||
                   wcscmp(actual,L"\u4f60\u597d\u5440")!=0) result=25;
                else trace("TSF inactive preserved-command replay refused PASS");
            }
        }
        if(context) context->Release();
        if(doc) doc->Release();
    }
    keys->Release();
    cleanup();
    if(!result && (selection_mode||hotkey_mode)) {
        wchar_t mode[4]{};
        if(GetEnvironmentVariableW(L"HAGEMI_NATIVE_ASSOCIATION_HOST",mode,4)==1&&mode[0]==L'1') {
            const auto evidence=bridge_trace();
            const std::string event="modern native association selection consumed under edit lock";
            const auto first=evidence.find(event,run_start);
            if(first==std::string::npos||evidence.find(event,first+event.size())!=std::string::npos)result=21;
            else trace("modern host lease was consumed exactly once PASS");
        }
    }
    return result;
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, INT show) {
    // WinMain's raw command line may preserve quotes inserted by Start-Process.
    // Use the Windows argv parser rather than comparing the raw string.
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 64;
    offline_mode = argc==2 && std::wcscmp(argv[1],L"--installed-offline-smoke")==0;
    selection_mode = argc==2 && std::wcscmp(argv[1],L"--selection-smoke")==0;
    hotkey_mode = argc==2 && std::wcscmp(argv[1],L"--hotkey-smoke")==0;
    e2e_mode = offline_mode || selection_mode || hotkey_mode || (argc == 2 && std::wcscmp(argv[1], L"--e2e-smoke") == 0);
    smoke_mode = e2e_mode || (argc == 2 && std::wcscmp(argv[1], L"--scope-smoke") == 0);
    const bool unexpected = argc != 1 && !smoke_mode;
    LocalFree(argv);
    if (unexpected || (e2e_mode && !authorized_e2e())) return 64;
    if (smoke_mode) SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    trace(offline_mode?"installed-offline-smoke entered":hotkey_mode ? "hotkey-smoke entered" : (selection_mode ? "selection-smoke entered" : (e2e_mode ? "e2e-smoke entered" : "scope-smoke entered")));

    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    trace("CoInitializeEx returned");
    if (FAILED(init)) return 1;
    struct Module {
        HMODULE handle = LoadLibraryExW(L"msctf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        ~Module() { if (handle) FreeLibrary(handle); }
    } msctf;
    if (msctf.handle)
        set_input_scope = reinterpret_cast<SetInputScopeFn>(
            GetProcAddress(msctf.handle, "SetInputScope"));
    trace("SetInputScope resolved");
    if (!set_input_scope) {
        if (!smoke_mode) MessageBoxW(nullptr, L"System SetInputScope unavailable; test cannot proceed.",
                    L"Hagemi test only", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }
    ITfThreadMgr* manager = nullptr;
    TfClientId client = TF_CLIENTID_NULL;
    if (smoke_mode) {
        trace("ThreadMgr CoCreateInstance starting");
        if (FAILED(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                __uuidof(ITfThreadMgr), reinterpret_cast<void**>(&manager))) || !manager) {
            CoUninitialize(); return 2;
        }
        trace("ThreadMgr activating");
        if (FAILED(manager->Activate(&client))) { manager->Release(); CoUninitialize(); return 2; }
    }
    auto clean = [&]() {
        if (manager) { manager->Deactivate(); manager->Release(); }
        CoUninitialize();
    };
    trace("registering window class");
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"HagemiSyntheticPreviewTestHost";
    if (!RegisterClassW(&wc)) { clean(); return 1; }
    trace("creating test host");
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Hagemi synthetic TSF preview test",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 500, 210,
                              nullptr, nullptr, instance, nullptr);
    if (!hwnd) { clean(); return 1; }
    trace("host created");
    ShowWindow(hwnd, show);
    SetFocus(chat);
    if (smoke_mode) {
        // Focus only our own synthetic controls; do not send any keystrokes.
        SetForegroundWindow(hwnd);
        if (e2e_mode) {
            const int result=run_e2e(hwnd,manager,client);
            clear_scopes(); DestroyWindow(hwnd); clean(); return result;
        }
        trace("probing chat");
        const bool positive = pump_and_probe(manager, client, chat, IS_CHAT, true);
        trace(positive ? "chat allowed" : "chat unproven");
        const bool denied_password_style = probe_password_style();
        trace(denied_password_style ? "password Edit style denied by shared pre-context gate" : "password Edit style unproven");
        // Independently verify the actual TSF scope path on an ordinary Edit
        // (no ES_PASSWORD style); require a real synchronous edit session.
        const bool denied_password_scope = pump_and_probe(manager, client, chat, IS_PASSWORD, false);
        trace(denied_password_scope ? "password InputScope denied in read-lock" : "password InputScope unproven");
        const bool denied_unknown = pump_and_probe(manager, client, chat, IS_DEFAULT, false);
        trace(denied_unknown ? "default denied" : "default unproven");
        clear_scopes();
        DestroyWindow(hwnd);
        clean();
        trace("cleanup returned");
        if (!positive) return 3;
        if (!denied_password_style) return 4;
        if (!denied_password_scope) return 6;
        if (!denied_unknown) return 5;
        return 0;
    }
    MSG msg{};
    BOOL next = 0;
    while ((next = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB)
            SetFocus(GetFocus() == chat ? password : chat);
        else { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    clean();
    return next < 0 ? 1 : 0;
}
