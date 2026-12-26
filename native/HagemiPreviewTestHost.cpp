// Synthetic UI solely for isolated TSF acceptance. Do not type real secrets.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <inputscope.h>
#include <objbase.h>

namespace {
HWND chat{}, password{};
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
            MessageBoxW(hwnd, L"InputScope setup failed; preview must stay disabled.",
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
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, INT show) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init)) return 1;
    struct Module {
        HMODULE handle = LoadLibraryExW(L"msctf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        ~Module() { if (handle) FreeLibrary(handle); }
    } msctf;
    if (msctf.handle)
        set_input_scope = reinterpret_cast<SetInputScopeFn>(
            GetProcAddress(msctf.handle, "SetInputScope"));
    if (!set_input_scope) {
        MessageBoxW(nullptr, L"System SetInputScope unavailable; test cannot proceed.",
                    L"Hagemi test only", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"HagemiSyntheticPreviewTestHost";
    if (!RegisterClassW(&wc)) { if (SUCCEEDED(init)) CoUninitialize(); return 1; }
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Hagemi synthetic TSF preview test",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 500, 210,
                              nullptr, nullptr, instance, nullptr);
    if (!hwnd) { if (SUCCEEDED(init)) CoUninitialize(); return 1; }
    ShowWindow(hwnd, show);
    SetFocus(chat);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB)
            SetFocus(GetFocus() == chat ? password : chat);
        else { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return 0;
}
