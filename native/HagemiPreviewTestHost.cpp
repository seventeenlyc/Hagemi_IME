// Synthetic UI solely for isolated TSF acceptance. Do not type real secrets.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <inputscope.h>
#include <objbase.h>
#include <cwchar>
#include <shellapi.h>
#include <cstring>
#include "HagemiTsfScopeGuard.hpp"

namespace {
HWND chat{}, password{};
bool smoke_mode = false;
void trace(const char* stage) {
    if (!smoke_mode) return;
    HANDLE file = CreateFileW(L"hagemi_scope_smoke.trace", FILE_APPEND_DATA, FILE_SHARE_READ,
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
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, INT show) {
    // WinMain's raw command line may preserve quotes inserted by Start-Process.
    // Use the Windows argv parser rather than comparing the raw string.
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 64;
    smoke_mode = argc == 2 && std::wcscmp(argv[1], L"--scope-smoke") == 0;
    const bool unexpected = argc != 1 && !smoke_mode;
    LocalFree(argv);
    if (unexpected) return 64;
    if (smoke_mode) SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    trace("scope-smoke entered");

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
