// Synthetic UI solely for isolated TSF acceptance. Do not type real secrets.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <inputscope.h>
#include <objbase.h>

namespace {
HWND chat{}, password{};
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
        if (FAILED(SetInputScope(chat, IS_CHAT)) || FAILED(SetInputScope(password, IS_PASSWORD))) {
            MessageBoxW(hwnd, L"InputScope setup failed; preview must stay disabled.",
                        L"Hagemi test only", MB_ICONWARNING);
        }
        SetFocus(chat);
        return 0;
    }
    if (msg == WM_DESTROY) {
        if (IsWindow(chat)) SetInputScope(chat, IS_DEFAULT);
        if (IsWindow(password)) SetInputScope(password, IS_DEFAULT);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, INT show) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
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
