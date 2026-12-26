#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <cstdlib>
#include <cstring>

#include "ai_shelf_layout.hpp"
#include "ai_shelf_renderer.hpp"

// Standalone Windows synthetic preview for HAGEMI-IME-001-AI-SHELF (rework r1).
// Uses WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW so it NEVER steals focus.
// Supports optional timed auto-exit test mode: --auto-exit-ms=<N> (e.g., --auto-exit-ms=1500).
// Zero real keyboard/mouse/TSF hooks, zero network, zero global hotkeys.

namespace {

constexpr UINT_PTR kAutoExitTimerId = 1;

UINT parse_auto_exit_ms(LPSTR cmd_line) {
    if (!cmd_line) return 0;
    const char* key = "--auto-exit-ms=";
    const char* found = std::strstr(cmd_line, key);
    if (!found) return 0;
    const long val = std::strtol(found + std::strlen(key), nullptr, 10);
    if (val <= 0 || val > 600000) return 0;
    return static_cast<UINT>(val);
}

LRESULT CALLBACK PreviewWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) {
            std::vector<hagemi::ai_shelf_ui::AiShelfCandidate> mock_items = {
                {"你好呀（模拟 AI 联想）", "AI", true},
                {"今天过得怎么样", "AI", true},
                {"需要我帮你润色这段话吗", "AI", true},
            };
            hagemi::ai_shelf_ui::AiShelfConfig cfg;
            cfg.dpi = 96;
            cfg.origin_x = 8;
            cfg.origin_y = 8;
            cfg.theme = hagemi::ai_shelf_ui::ShelfThemeMode::Dark;

            const auto layout = hagemi::ai_shelf_ui::compute_ai_shelf_layout(mock_items, cfg);
            hagemi::ai_shelf_ui::Win32GdiShelfBackend backend(hdc);
            hagemi::ai_shelf_ui::render_ai_shelf(layout, backend);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_TIMER && wp == kAutoExitTimerId) {
        KillTimer(hwnd, kAutoExitTimerId);
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR lpCmdLine, int) {
    const wchar_t* kClassName = L"HagemiAiShelfPreviewWnd";
    WNDCLASSW wc = {};
    wc.lpfnWndProc = PreviewWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    if (!RegisterClassW(&wc)) {
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kClassName, L"Hagemi AI Shelf Preview (Mock)",
        WS_POPUP | WS_BORDER,
        200, 200, 500, 130,
        nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        return 1;
    }

    const UINT auto_exit_ms = parse_auto_exit_ms(lpCmdLine);
    if (auto_exit_ms > 0) {
        if (!SetTimer(hwnd, kAutoExitTimerId, auto_exit_ms, nullptr)) {
            DestroyWindow(hwnd);
            return 1;
        }
    }

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);

    MSG msg{};
    BOOL ret = 0;
    while ((ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ret == -1) {
        return 1;
    }
    return static_cast<int>(msg.wParam);
}

#endif // _WIN32