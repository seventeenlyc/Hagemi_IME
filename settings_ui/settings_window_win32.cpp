#ifdef _WIN32

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <string>

#include "settings_model.hpp"
#include "settings_theme.hpp"

// Standalone Win32 desktop settings window for HAGEMI-IME-001-SETTINGS (rework r1).
// Strictly mock-only:
//   - Zero writes to Windows Credential Manager or system registry.
//   - Zero network requests.
//   - Zero global IME installation or keyboard hooks.
//   - Displays API key status ONLY ("已设置" / "未设置").

namespace {

enum ControlId : int {
    IDC_CHK_EN_DEFAULT = 101,
    IDC_CHK_CN_PUNCT = 102,
    IDC_CHK_FUZZY = 103,
    IDC_CHK_DARK_THEME = 104,
    IDC_EDIT_PAGE_SIZE = 105,
    IDC_CHK_AI_SUGGEST = 201,
    IDC_COMBO_PROVIDER = 202,
    IDC_EDIT_MODEL_NAME = 203,
    IDC_LBL_KEY_STATUS = 204,
    IDC_BTN_TOGGLE_KEY_MOCK = 205,
    IDC_CHK_MIC_ASR = 301,
    IDC_CHK_LIVE_MODE = 302,
    IDC_CHK_AGENT_WRITE = 303,
    IDC_CHK_AGENT_CONFIRM = 304,
    IDC_BTN_SAVE = 401,
    IDC_BTN_RESET = 402,
};

const char* kMockConfigFile = "settings_mock.cfg";

struct AppState {
    hagemi::settings_ui::SettingsConfig cfg;
    HBRUSH bg_brush = nullptr;
    HWND hwnd_key_status = nullptr;
    HWND hwnd_en_default = nullptr;
    HWND hwnd_cn_punct = nullptr;
    HWND hwnd_fuzzy = nullptr;
    HWND hwnd_dark = nullptr;
    HWND hwnd_page_size = nullptr;
    HWND hwnd_ai_suggest = nullptr;
    HWND hwnd_provider = nullptr;
    HWND hwnd_model = nullptr;
    HWND hwnd_mic = nullptr;
    HWND hwnd_live = nullptr;
    HWND hwnd_agent_write = nullptr;
    HWND hwnd_agent_confirm = nullptr;
};

AppState g_state;

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

void refresh_theme_brush() {
    if (g_state.bg_brush) {
        DeleteObject(g_state.bg_brush);
    }
    const auto pal = hagemi::settings_ui::get_theme_palette(g_state.cfg.theme_mode);
    g_state.bg_brush = CreateSolidBrush(
        static_cast<COLORREF>(hagemi::settings_ui::rgb_to_colorref(pal.bg_rgb)));
}

void sync_status_and_deps_to_ui() {
    const wchar_t* status_text = g_state.cfg.api_key_configured
        ? L"API 密钥状态（模拟，非真实凭据）：已设置"
        : L"API 密钥状态（模拟，非真实凭据）：未设置";
    SetWindowTextW(g_state.hwnd_key_status, status_text);
    SendMessageW(g_state.hwnd_ai_suggest, BM_SETCHECK, g_state.cfg.enable_ai_suggest ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_live, BM_SETCHECK, g_state.cfg.enable_live_mode ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_agent_confirm, BM_SETCHECK, BST_CHECKED, 0);
}

void sync_cfg_to_ui() {
    SendMessageW(g_state.hwnd_en_default, BM_SETCHECK, g_state.cfg.default_english_mode ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_cn_punct, BM_SETCHECK, g_state.cfg.chinese_punctuation ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_fuzzy, BM_SETCHECK, g_state.cfg.fuzzy_pinyin ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_dark, BM_SETCHECK, g_state.cfg.theme_mode == hagemi::settings_ui::ThemeMode::Dark ? BST_CHECKED : BST_UNCHECKED, 0);

    const std::wstring page_str = std::to_wstring(g_state.cfg.candidate_page_size);
    SetWindowTextW(g_state.hwnd_page_size, page_str.c_str());

    int prov_idx = 0;
    if (g_state.cfg.model_provider == "openai_compat") prov_idx = 1;
    else if (g_state.cfg.model_provider == "gemini_api") prov_idx = 2;
    SendMessageW(g_state.hwnd_provider, CB_SETCURSEL, prov_idx, 0);

    SetWindowTextW(g_state.hwnd_model, utf8_to_wide(g_state.cfg.model_name).c_str());
    SendMessageW(g_state.hwnd_mic, BM_SETCHECK, g_state.cfg.enable_mic_asr ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_state.hwnd_agent_write, BM_SETCHECK, g_state.cfg.enable_agent_write ? BST_CHECKED : BST_UNCHECKED, 0);
    sync_status_and_deps_to_ui();
}

hagemi::settings_ui::ValidationReport sync_ui_to_cfg() {
    g_state.cfg.default_english_mode = (SendMessageW(g_state.hwnd_en_default, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.chinese_punctuation = (SendMessageW(g_state.hwnd_cn_punct, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.fuzzy_pinyin = (SendMessageW(g_state.hwnd_fuzzy, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.theme_mode = (SendMessageW(g_state.hwnd_dark, BM_GETCHECK, 0, 0) == BST_CHECKED)
        ? hagemi::settings_ui::ThemeMode::Dark
        : hagemi::settings_ui::ThemeMode::Light;

    wchar_t buf[128] = {};
    GetWindowTextW(g_state.hwnd_page_size, buf, 128);
    g_state.cfg.candidate_page_size = _wtoi(buf);

    g_state.cfg.enable_ai_suggest = (SendMessageW(g_state.hwnd_ai_suggest, BM_GETCHECK, 0, 0) == BST_CHECKED);
    const LRESULT sel = SendMessageW(g_state.hwnd_provider, CB_GETCURSEL, 0, 0);
    if (sel == 1) g_state.cfg.model_provider = "openai_compat";
    else if (sel == 2) g_state.cfg.model_provider = "gemini_api";
    else g_state.cfg.model_provider = "mock_local";

    wchar_t mbuf[256] = {};
    GetWindowTextW(g_state.hwnd_model, mbuf, 256);
    g_state.cfg.model_name = wide_to_utf8(std::wstring(mbuf));

    g_state.cfg.enable_mic_asr = (SendMessageW(g_state.hwnd_mic, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.enable_live_mode = (SendMessageW(g_state.hwnd_live, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.enable_agent_write = (SendMessageW(g_state.hwnd_agent_write, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_state.cfg.agent_confirm_every_action = true;

    return hagemi::settings_ui::validate_and_normalize(g_state.cfg);
}

bool controls_valid() {
    return g_state.hwnd_en_default && g_state.hwnd_cn_punct && g_state.hwnd_fuzzy &&
           g_state.hwnd_dark && g_state.hwnd_page_size && g_state.hwnd_ai_suggest &&
           g_state.hwnd_provider && g_state.hwnd_model && g_state.hwnd_key_status &&
           g_state.hwnd_mic && g_state.hwnd_live && g_state.hwnd_agent_write &&
           g_state.hwnd_agent_confirm;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            CreateWindowW(L"STATIC", L"【模拟 / Mock 原型】未连接真实输入法、系统凭据或云端 API",
                          WS_CHILD | WS_VISIBLE, 20, 14, 500, 22, hwnd, nullptr, nullptr, nullptr);

            CreateWindowW(L"STATIC", L"一、基础输入与主题设置", WS_CHILD | WS_VISIBLE, 20, 46, 260, 20, hwnd, nullptr, nullptr, nullptr);
            g_state.hwnd_en_default = CreateWindowW(L"BUTTON", L"默认英文模式", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 70, 180, 22, hwnd, (HMENU)IDC_CHK_EN_DEFAULT, nullptr, nullptr);
            g_state.hwnd_cn_punct = CreateWindowW(L"BUTTON", L"中文全角标点", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 220, 70, 180, 22, hwnd, (HMENU)IDC_CHK_CN_PUNCT, nullptr, nullptr);
            g_state.hwnd_fuzzy = CreateWindowW(L"BUTTON", L"模糊音（占位）", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 96, 180, 22, hwnd, (HMENU)IDC_CHK_FUZZY, nullptr, nullptr);
            g_state.hwnd_dark = CreateWindowW(L"BUTTON", L"Gemini 紫系深色主题", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 220, 96, 200, 22, hwnd, (HMENU)IDC_CHK_DARK_THEME, nullptr, nullptr);
            CreateWindowW(L"STATIC", L"每页候选词数量 (3-9)：", WS_CHILD | WS_VISIBLE, 28, 126, 160, 20, hwnd, nullptr, nullptr, nullptr);
            g_state.hwnd_page_size = CreateWindowW(L"EDIT", L"5", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 195, 124, 48, 22, hwnd, (HMENU)IDC_EDIT_PAGE_SIZE, nullptr, nullptr);

            CreateWindowW(L"STATIC", L"二、AI 联想与模型配置（默认关闭）", WS_CHILD | WS_VISIBLE, 20, 162, 320, 20, hwnd, nullptr, nullptr, nullptr);
            g_state.hwnd_ai_suggest = CreateWindowW(L"BUTTON", L"启用 AI 联想（模拟）", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 186, 220, 22, hwnd, (HMENU)IDC_CHK_AI_SUGGEST, nullptr, nullptr);
            g_state.hwnd_provider = CreateWindowW(L"COMBOBOX", nullptr, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 28, 214, 180, 120, hwnd, (HMENU)IDC_COMBO_PROVIDER, nullptr, nullptr);
            if (g_state.hwnd_provider) {
                SendMessageW(g_state.hwnd_provider, CB_ADDSTRING, 0, (LPARAM)L"mock_local");
                SendMessageW(g_state.hwnd_provider, CB_ADDSTRING, 0, (LPARAM)L"openai_compat");
                SendMessageW(g_state.hwnd_provider, CB_ADDSTRING, 0, (LPARAM)L"gemini_api");
            }
            g_state.hwnd_model = CreateWindowW(L"EDIT", L"mock-suggest-v1", WS_CHILD | WS_VISIBLE | WS_BORDER, 220, 214, 240, 24, hwnd, (HMENU)IDC_EDIT_MODEL_NAME, nullptr, nullptr);
            g_state.hwnd_key_status = CreateWindowW(L"STATIC", L"API 密钥状态（模拟，非真实凭据）：未设置", WS_CHILD | WS_VISIBLE, 28, 246, 285, 20, hwnd, (HMENU)IDC_LBL_KEY_STATUS, nullptr, nullptr);
            CreateWindowW(L"BUTTON", L"切换模拟密钥状态", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 320, 243, 150, 26, hwnd, (HMENU)IDC_BTN_TOGGLE_KEY_MOCK, nullptr, nullptr);

            CreateWindowW(L"STATIC", L"三、语音与 Agent 权限（默认关闭 / 逐次确认强制）", WS_CHILD | WS_VISIBLE, 20, 282, 420, 20, hwnd, nullptr, nullptr, nullptr);
            g_state.hwnd_mic = CreateWindowW(L"BUTTON", L"启用麦克风 / ASR（模拟，需明确授权）", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 306, 380, 22, hwnd, (HMENU)IDC_CHK_MIC_ASR, nullptr, nullptr);
            g_state.hwnd_live = CreateWindowW(L"BUTTON", L"启用 Live 实时陪聊（模拟，依赖 AI 开关）", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 332, 380, 22, hwnd, (HMENU)IDC_CHK_LIVE_MODE, nullptr, nullptr);
            g_state.hwnd_agent_write = CreateWindowW(L"BUTTON", L"允许 Agent 写入权限（模拟，默认只读）", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 28, 358, 380, 22, hwnd, (HMENU)IDC_CHK_AGENT_WRITE, nullptr, nullptr);
            // Permanently checked & disabled so confirmation can NEVER be turned off.
            g_state.hwnd_agent_confirm = CreateWindowW(L"BUTTON", L"Agent 写入前逐次确认（强制开启，不可关闭）", WS_CHILD | WS_VISIBLE | WS_DISABLED | BS_CHECKBOX, 28, 384, 420, 22, hwnd, (HMENU)IDC_CHK_AGENT_CONFIRM, nullptr, nullptr);

            CreateWindowW(L"BUTTON", L"保存模拟配置", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 140, 426, 120, 32, hwnd, (HMENU)IDC_BTN_SAVE, nullptr, nullptr);
            CreateWindowW(L"BUTTON", L"恢复安全默认", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 280, 426, 120, 32, hwnd, (HMENU)IDC_BTN_RESET, nullptr, nullptr);

            if (!controls_valid()) {
                return -1;
            }

            (void)hagemi::settings_ui::load_mock_config_from_file(kMockConfigFile, g_state.cfg);
            refresh_theme_brush();
            sync_cfg_to_ui();
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == IDC_CHK_DARK_THEME) {
                g_state.cfg.theme_mode = (SendMessageW(g_state.hwnd_dark, BM_GETCHECK, 0, 0) == BST_CHECKED)
                    ? hagemi::settings_ui::ThemeMode::Dark
                    : hagemi::settings_ui::ThemeMode::Light;
                refresh_theme_brush();
                InvalidateRect(hwnd, nullptr, TRUE);
            } else if (id == IDC_BTN_TOGGLE_KEY_MOCK) {
                // Sync unsaved edits FIRST, then flip mock key status and refresh ONLY status/deps.
                (void)sync_ui_to_cfg();
                g_state.cfg.api_key_configured = !g_state.cfg.api_key_configured;
                (void)hagemi::settings_ui::validate_and_normalize(g_state.cfg);
                sync_status_and_deps_to_ui();
            } else if (id == IDC_CHK_MIC_ASR && SendMessageW(g_state.hwnd_mic, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                const int ans = MessageBoxW(hwnd, L"是否确认启用模拟麦克风 / ASR 开关？（当前为 Mock 原型，不实际采集音频）",
                                            L"权限确认", MB_YESNO | MB_ICONQUESTION);
                if (ans != IDYES) {
                    SendMessageW(g_state.hwnd_mic, BM_SETCHECK, BST_UNCHECKED, 0);
                }
            } else if (id == IDC_CHK_AGENT_WRITE && SendMessageW(g_state.hwnd_agent_write, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                const int ans = MessageBoxW(hwnd, L"Agent 默认只读。启用模拟写入后每次操作仍需逐次确认，是否继续？",
                                            L"权限确认", MB_YESNO | MB_ICONWARNING);
                if (ans != IDYES) {
                    SendMessageW(g_state.hwnd_agent_write, BM_SETCHECK, BST_UNCHECKED, 0);
                }
            } else if (id == IDC_BTN_SAVE) {
                const auto report = sync_ui_to_cfg();
                sync_cfg_to_ui();
                if (hagemi::settings_ui::save_mock_config_to_file(kMockConfigFile, g_state.cfg)) {
                    const wchar_t* ok_msg = report.modified_by_clamp
                        ? L"已保存至本地模拟配置 settings_mock.cfg（部分非法字段已按安全默认修正）。"
                        : L"已保存至本地模拟配置文件 settings_mock.cfg（未写入系统凭据库）。";
                    MessageBoxW(hwnd, ok_msg, L"保存成功", MB_OK | MB_ICONINFORMATION);
                } else {
                    MessageBoxW(hwnd, L"保存失败：无法写入 settings_mock.cfg，请检查当前工作目录权限。",
                                L"保存错误", MB_OK | MB_ICONERROR);
                }
            } else if (id == IDC_BTN_RESET) {
                g_state.cfg = hagemi::settings_ui::SettingsConfig{};
                refresh_theme_brush();
                sync_cfg_to_ui();
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wp;
            const auto pal = hagemi::settings_ui::get_theme_palette(g_state.cfg.theme_mode);
            SetTextColor(hdc, static_cast<COLORREF>(hagemi::settings_ui::rgb_to_colorref(pal.text_primary_rgb)));
            SetBkColor(hdc, static_cast<COLORREF>(hagemi::settings_ui::rgb_to_colorref(pal.bg_rgb)));
            return (LRESULT)g_state.bg_brush;
        }
        case WM_ERASEBKGND: {
            HDC hdc = (HDC)wp;
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, g_state.bg_brush);
            return 1;
        }
        case WM_DESTROY:
            if (g_state.bg_brush) {
                DeleteObject(g_state.bg_brush);
                g_state.bg_brush = nullptr;
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    const wchar_t* kClassName = L"HagemiImeSettingsMockWnd";
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&wc)) {
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        0, kClassName, L"Hagemi IME 设置（Mock 原型）",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 540, 520,
        nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    BOOL next = 0;
    while ((next = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return next < 0 ? 1 : static_cast<int>(msg.wParam);
}

#endif // _WIN32