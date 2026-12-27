#include "formal_settings_model.hpp"
#ifdef _WIN32
#include "windows_settings_control_client.hpp"
#endif

#include <cctype>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

namespace {

using hagemi::app_settings::ProviderChoice;
using hagemi::app_settings::kMaxContextChars;
using hagemi::app_settings::kMaxModelIdLen;
using hagemi::settings_ui::formal::FormalSettingsModel;
using hagemi::settings_ui::formal::SaveOutcomeState;
using hagemi::settings_ui::formal::ThemeMode;
using hagemi::settings_ui::formal::get_disabled_placeholders;
using hagemi::settings_ui::formal::rgb_to_colorref;

constexpr int kIdChkAiEnabled = 101;
constexpr int kIdCmbProvider = 102;
constexpr int kIdEdtModel = 103;
constexpr int kIdEdtMaxCtx = 104;
constexpr int kIdBtnSave = 105;
constexpr int kIdBtnTheme = 106;
constexpr int kIdLblCred = 107;
constexpr int kIdLblStatus = 108;
constexpr int kIdLblDirty = 109;
constexpr int kIdChkDisabledBase = 200;

struct WindowState {
    FormalSettingsModel model;
    std::shared_ptr<hagemi::settings_ui::formal::WindowsSettingsControlClient> control;
    HWND header = nullptr;
    HWND window = nullptr;
    HBRUSH bg_brush = nullptr;
    HBRUSH surface_brush = nullptr;
    HWND chk_ai = nullptr;
    HWND cmb_provider = nullptr;
    HWND edt_model = nullptr;
    HWND edt_max_ctx = nullptr;
    HWND lbl_cred = nullptr;
    HWND lbl_status = nullptr;
    HWND lbl_dirty = nullptr;
    bool updating_ui = false;
    bool controls_ready = false;
    hagemi::app_settings::SettingsStatus initial_load_status = hagemi::app_settings::SettingsStatus::MissingFile;

    explicit WindowState(std::filesystem::path root_dir,
                         std::shared_ptr<hagemi::settings_ui::formal::WindowsSettingsControlClient> control = {})
        : model(std::move(root_dir),control), control(std::move(control)) {
        if(this->control) model.reset_worker_connection(this->control->instance());
    }

    ~WindowState() {
        if (bg_brush) DeleteObject(bg_brush);
        if (surface_brush) DeleteObject(surface_brush);
    }

    void rebuild_brushes() {
        if (bg_brush) DeleteObject(bg_brush);
        if (surface_brush) DeleteObject(surface_brush);
        const auto p = model.current_palette();
        bg_brush = CreateSolidBrush(static_cast<COLORREF>(rgb_to_colorref(p.bg_rgb)));
        surface_brush = CreateSolidBrush(static_cast<COLORREF>(rgb_to_colorref(p.surface_rgb)));
    }
};

// Strict UTF-8 -> UTF-16 conversion; returns false on invalid input.
bool utf8_to_wide_strict(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.empty()) {
        return true;
    }
    if (s.size() > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return false;
    }
    out.assign(static_cast<std::size_t>(needed), L'\0');
    const int written = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), &out[0], needed);
    if (written != needed) {
        out.clear();
        return false;
    }
    return true;
}

// Strict UTF-16 -> UTF-8 conversion; returns false on invalid surrogates.
bool wide_to_utf8_strict(const std::wstring& s, std::string& out) {
    out.clear();
    if (s.empty()) {
        return true;
    }
    if (s.size() > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return false;
    }
    out.assign(static_cast<std::size_t>(needed), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()),
        &out[0], needed, nullptr, nullptr);
    if (written != needed) {
        out.clear();
        return false;
    }
    return true;
}

bool get_window_text_w_strict(HWND hwnd, std::wstring& out) {
    out.clear();
    if (!hwnd) {
        return false;
    }
    SetLastError(0);
    const int len = GetWindowTextLengthW(hwnd);
    if (len == 0 && GetLastError() != 0) {
        return false;
    }
    if (len <= 0) {
        return true;
    }
    if (static_cast<std::size_t>(len) > kMaxModelIdLen) return false;
    std::wstring buf(static_cast<std::size_t>(len) + 1U, L'\0');
    SetLastError(0);
    const int copied = GetWindowTextW(hwnd, &buf[0], static_cast<int>(buf.size()));
    if (copied != len || (copied == 0 && GetLastError() != 0)) {
        return false;
    }
    buf.resize(static_cast<std::size_t>(copied));
    out = std::move(buf);
    return true;
}

bool parse_strict_context_chars(const std::string& raw, std::size_t& out) noexcept {
    if (raw.empty() || raw.size() > 3U) {
        return false;
    }
    std::size_t value = 0U;
    for (char ch : raw) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10U + static_cast<std::size_t>(ch - '0');
        if (value > kMaxContextChars) {
            return false;
        }
    }
    out = value;
    return true;
}

void refresh_labels(WindowState* st, bool refresh_credentials = false) {
    if (!st || !st->controls_ready) {
        return;
    }
    if (refresh_credentials) {
        const auto status = st->model.current_credential_status();
        if (hagemi::app_settings::is_valid_provider(st->model.draft().provider) &&
            status == hagemi::settings_ui::formal::CredentialStatus::Unavailable)
            st->model.note_worker_unavailable();
        std::wstring wcred;
        if (utf8_to_wide_strict(
                std::string("最近查询：") + hagemi::settings_ui::formal::credential_status_label_zh(status),
                wcred)) {
            SetWindowTextW(st->lbl_cred, wcred.c_str());
        } else {
            SetWindowTextW(st->lbl_cred, L"凭据状态：不可用");
        }
    }

    const bool connected = st->control && !st->control->instance().empty();
    SetWindowTextW(st->window, connected ? L"哈gemi 正式设置（隔离控制已连接）" : L"哈gemi 正式设置（离线切片）");
    SetWindowTextW(st->header, connected ? L"哈gemi 正式设置（隔离控制已连接 / 无凭据读写）" :
                                         L"哈gemi 正式设置（离线切片 / 无凭据读写）");
    const auto& out = st->model.last_outcome();
    std::string status_text = out.message_zh;
    if (out.state == SaveOutcomeState::None) {
        using hagemi::app_settings::SettingsStatus;
        if (st->initial_load_status == SettingsStatus::Ok)
            status_text = "状态：已读回磁盘设置，后台生效未确认。";
        else if (st->initial_load_status == SettingsStatus::MissingFile)
            status_text = "状态：未发现设置文件，使用安全默认设置。";
        else
            status_text = "状态：设置读取失败，使用安全默认设置（不确认后台生效）。";
    }
    std::wstring wstatus;
    if (utf8_to_wide_strict(status_text, wstatus)) {
        SetWindowTextW(st->lbl_status, wstatus.c_str());
    } else {
        SetWindowTextW(st->lbl_status, L"状态：文本编码错误");
    }

    SetWindowTextW(
        st->lbl_dirty,
        st->model.is_dirty() ? L"有未保存的编辑" : L"当前无未保存更改");
}

void sync_draft_from_controls(WindowState* st, bool refresh_credentials = false) {
    if (!st || !st->controls_ready || st->updating_ui) {
        return;
    }
    st->model.set_draft_ai_features_enabled(
        SendMessageW(st->chk_ai, BM_GETCHECK, 0, 0) == BST_CHECKED);

    const int sel = static_cast<int>(SendMessageW(st->cmb_provider, CB_GETCURSEL, 0, 0));
    if (sel == 1) {
        st->model.set_draft_provider(ProviderChoice::OpenAiCompat);
    } else if (sel == 2) {
        st->model.set_draft_provider(ProviderChoice::GeminiApi);
    } else if (sel == 0) {
        st->model.set_draft_provider(ProviderChoice::MockLocal);
    } else {
        st->model.set_draft_provider(static_cast<ProviderChoice>(-1));
    }

    std::wstring wmodel;
    std::string model_utf8;
    if (get_window_text_w_strict(st->edt_model, wmodel) &&
        wide_to_utf8_strict(wmodel, model_utf8)) {
        st->model.set_draft_model_id(std::move(model_utf8));
    } else {
        // Force deterministic validation failure without echoing invalid input.
        st->model.set_draft_model_id(std::string(kMaxModelIdLen + 1U, 'x'));
    }

    std::wstring wctx;
    std::string ctx_utf8;
    std::size_t parsed_ctx = 0U;
    if (get_window_text_w_strict(st->edt_max_ctx, wctx) &&
        wide_to_utf8_strict(wctx, ctx_utf8) &&
        parse_strict_context_chars(ctx_utf8, parsed_ctx)) {
        st->model.set_draft_max_context_chars(parsed_ctx);
    } else {
        // Trigger validation rejection without echoing raw input.
        st->model.set_draft_max_context_chars(kMaxContextChars + 1U);
    }
    refresh_labels(st, refresh_credentials);
}

void sync_controls_from_draft(WindowState* st) {
    if (!st || !st->controls_ready) {
        return;
    }
    st->updating_ui = true;
    const auto& d = st->model.draft();
    SendMessageW(st->chk_ai, BM_SETCHECK, d.ai_features_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->cmb_provider, CB_SETCURSEL, static_cast<WPARAM>(static_cast<int>(d.provider)), 0);
    std::wstring wmodel;
    if (utf8_to_wide_strict(d.model_id, wmodel)) {
        SetWindowTextW(st->edt_model, wmodel.c_str());
    } else {
        SetWindowTextW(st->edt_model, L"");
    }
    SetWindowTextW(st->edt_max_ctx, std::to_wstring(d.max_context_chars).c_str());
    st->updating_ui = false;
    refresh_labels(st, true);
}

struct LaunchOptions { std::filesystem::path root; bool use_fixture=false; };
LaunchOptions parse_root_arg(LPWSTR cmdline) {
    if (!cmdline || cmdline[0] == L'\0') {
        return {};
    }
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmdline, &argc);
    if (!argv) {
        return {};
    }
    LaunchOptions opts;
    if ((argc == 3 || (argc==4 && std::wstring(argv[3])==L"--fixture-control")) &&
        std::wstring(argv[1]) == L"--root") {
        opts.root=std::filesystem::path(argv[2]);
        opts.use_fixture=(argc==4);
    }
    LocalFree(argv);
    return opts;
}

HWND create_ctrl(DWORD ex_style, LPCWSTR cls, LPCWSTR text, DWORD style,
                 int x, int y, int w, int h, HWND parent, int id, HINSTANCE hi) {
    return CreateWindowExW(
        ex_style, cls, text, style, x, y, w, h, parent,
        id >= 0 ? reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)) : nullptr,
        hi, nullptr);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WindowState* st = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<WindowState*>(cs->lpCreateParams);
            if (!st) {
                return -1;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->rebuild_brushes();
            if (!st->bg_brush || !st->surface_brush) {
                return -1;
            }
            st->initial_load_status = st->model.load_from_disk().status;

            HINSTANCE hi = cs->hInstance;
            st->window = hwnd;
            st->header = create_ctrl(0, L"STATIC", L"哈gemi 正式设置（离线切片 / 无凭据读写）",
                             WS_CHILD | WS_VISIBLE, 20, 14, 460, 24, hwnd, -1, hi);
            if (!st->header) {
                return -1;
            }
            if (!create_ctrl(0, L"BUTTON", L"切换浅/暗紫色主题",
                             WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 480, 12, 160, 28,
                             hwnd, kIdBtnTheme, hi)) {
                return -1;
            }

            st->chk_ai = create_ctrl(
                0, L"BUTTON", L"启用 AI 总开关（默认关闭）",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 20, 52, 320, 24,
                hwnd, kIdChkAiEnabled, hi);
            if (!st->chk_ai) return -1;

            if (!create_ctrl(0, L"STATIC", L"Provider:",
                             WS_CHILD | WS_VISIBLE, 20, 88, 90, 22, hwnd, -1, hi)) {
                return -1;
            }
            st->cmb_provider = create_ctrl(
                0, L"COMBOBOX", L"",
                WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 120, 84, 220, 120,
                hwnd, kIdCmbProvider, hi);
            if (!st->cmb_provider) return -1;
            SendMessageW(st->cmb_provider, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"mock_local"));
            SendMessageW(st->cmb_provider, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"openai_compat"));
            SendMessageW(st->cmb_provider, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"gemini_api"));

            if (!create_ctrl(0, L"STATIC", L"Model ID:",
                             WS_CHILD | WS_VISIBLE, 20, 124, 90, 22, hwnd, -1, hi)) {
                return -1;
            }
            st->edt_model = create_ctrl(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 120, 120, 320, 24,
                hwnd, kIdEdtModel, hi);
            if (!st->edt_model) return -1;
            SendMessageW(st->edt_model, EM_LIMITTEXT, static_cast<WPARAM>(kMaxModelIdLen), 0);

            if (!create_ctrl(0, L"STATIC", L"最大上下文字符 (<=128):",
                             WS_CHILD | WS_VISIBLE, 20, 160, 190, 22, hwnd, -1, hi)) {
                return -1;
            }
            st->edt_max_ctx = create_ctrl(
                0, L"EDIT", L"0",
                WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER, 220, 156, 80, 24,
                hwnd, kIdEdtMaxCtx, hi);
            if (!st->edt_max_ctx) return -1;
            SendMessageW(st->edt_max_ctx, EM_LIMITTEXT, 3U, 0);

            st->lbl_cred = create_ctrl(
                0, L"STATIC", L"",
                WS_CHILD | WS_VISIBLE, 20, 192, 600, 22,
                hwnd, kIdLblCred, hi);
            if (!st->lbl_cred) return -1;

            if (!create_ctrl(0, L"STATIC", L"未接入权限（本阶段禁用占位）：",
                             WS_CHILD | WS_VISIBLE, 20, 224, 400, 22, hwnd, -1, hi)) {
                return -1;
            }

            const auto& placeholders = get_disabled_placeholders();
            int y = 250;
            for (std::size_t i = 0; i < hagemi::settings_ui::formal::kDisabledPlaceholderCount; ++i) {
                std::string text = std::string(placeholders[i].label_zh) + " — " + placeholders[i].reason_zh;
                std::wstring wtext;
                if (!utf8_to_wide_strict(text, wtext)) {
                    wtext = L"未接入权限（禁用占位）";
                }
                HWND chk = create_ctrl(
                    0, L"BUTTON", wtext.c_str(),
                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 32, y, 590, 22,
                    hwnd, kIdChkDisabledBase + static_cast<int>(i), hi);
                if (!chk) return -1;
                EnableWindow(chk, FALSE);
                y += 28;
            }

            if (!create_ctrl(0, L"BUTTON", L"保存并请求后台应用",
                             WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 20, 376, 190, 32,
                             hwnd, kIdBtnSave, hi)) {
                return -1;
            }

            st->lbl_dirty = create_ctrl(
                0, L"STATIC", L"",
                WS_CHILD | WS_VISIBLE, 224, 382, 220, 22,
                hwnd, kIdLblDirty, hi);
            if (!st->lbl_dirty) return -1;

            st->lbl_status = create_ctrl(
                0, L"STATIC", L"",
                WS_CHILD | WS_VISIBLE, 20, 420, 620, 44,
                hwnd, kIdLblStatus, hi);
            if (!st->lbl_status) return -1;

            st->controls_ready = true;
            sync_controls_from_draft(st);
            return 0;
        }
        case WM_COMMAND: {
            if (!st || !st->controls_ready) break;
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);
            if (id == kIdBtnTheme && code == BN_CLICKED) {
                st->model.set_theme(st->model.theme() == ThemeMode::Light
                                        ? ThemeMode::Dark
                                        : ThemeMode::Light);
                st->rebuild_brushes();
                InvalidateRect(hwnd, nullptr, TRUE);
                return 0;
            }
            if (id == kIdBtnSave && code == BN_CLICKED) {
                sync_draft_from_controls(st);
                const auto outcome = st->model.save_and_apply();
                refresh_labels(st, outcome.state != SaveOutcomeState::DiskSaveFailed);
                InvalidateRect(hwnd, nullptr, TRUE);
                return 0;
            }
            if ((id == kIdChkAiEnabled && code == BN_CLICKED) ||
                (id == kIdCmbProvider && code == CBN_SELCHANGE) ||
                ((id == kIdEdtModel || id == kIdEdtMaxCtx) && code == EN_CHANGE)) {
                sync_draft_from_controls(st, id == kIdCmbProvider);
                return 0;
            }
            break;
        }
        case WM_CTLCOLORSTATIC: {
            if (!st || !st->bg_brush) break;
            HDC hdc = reinterpret_cast<HDC>(wp);
            const auto p = st->model.current_palette();
            SetBkColor(hdc, static_cast<COLORREF>(rgb_to_colorref(p.bg_rgb)));
            const int cid = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
            if (cid == kIdLblStatus) {
                std::uint32_t fg = p.text_primary_rgb;
                if (st->model.last_outcome().state == SaveOutcomeState::AppliedConfirmed) {
                    fg = p.status_ok_rgb;
                } else if (st->model.last_outcome().state == SaveOutcomeState::SavedDiskNotApplied) {
                    fg = p.status_warn_rgb;
                } else if (st->model.last_outcome().state == SaveOutcomeState::DiskSaveFailed) {
                    fg = p.status_err_rgb;
                }
                SetTextColor(hdc, static_cast<COLORREF>(rgb_to_colorref(fg)));
            } else {
                SetTextColor(hdc, static_cast<COLORREF>(rgb_to_colorref(p.text_primary_rgb)));
            }
            return reinterpret_cast<LRESULT>(st->bg_brush);
        }
        case WM_ERASEBKGND: {
            if (!st || !st->bg_brush) break;
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, st->bg_brush);
            return 1;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR cmdline, int show_cmd) try {
    (void)cmdline;
    auto opts=parse_root_arg(GetCommandLineW());
    std::shared_ptr<hagemi::settings_ui::formal::WindowsSettingsControlClient> control;
    std::filesystem::path checked_root;
    if(opts.use_fixture && opts.root.is_absolute() &&
       hagemi::app_settings::AppSettingsStore::validate_root(opts.root,checked_root)) {
        wchar_t module[32768]{};
        const DWORD n=GetModuleFileNameW(nullptr,module,static_cast<DWORD>(sizeof(module)/sizeof(module[0])));
        if(n>0&&n<sizeof(module)/sizeof(module[0])) {
            const auto exe=std::filesystem::path(std::wstring(module,n)).parent_path()/L"hagemi_settings_control_fixture.exe";
            control=std::make_shared<hagemi::settings_ui::formal::WindowsSettingsControlClient>(exe,checked_root);
        }
    }
    WindowState state(opts.root,control);

    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hi;
    wc.lpszClassName = L"HagemiFormalSettingsWnd";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (RegisterClassW(&wc) == 0) {
        return 1;
    }

    HWND hwnd = CreateWindowW(
        wc.lpszClassName,
        control && !control->instance().empty() ? L"哈gemi 正式设置（隔离控制已连接）" : L"哈gemi 正式设置（离线切片）",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 680, 520,
        nullptr, nullptr, hi, &state);
    if (!hwnd) {
        return 1;
    }

    ShowWindow(hwnd, show_cmd);
    UpdateWindow(hwnd);

    MSG msg{};
    for (;;) {
        const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
        if (ret == -1) {
            return 1;
        }
        if (ret == 0) {
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
} catch (...) {
    // Do not expose filesystem paths or terminate through the Win32 entry point.
    return 1;
}

#else

int main() {
    std::cout << "hagemi_formal_settings_win32 requires Windows Win32 API.\n";
    return 0;
}

#endif
