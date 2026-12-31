// Hagemi IME Native Settings Center (HagemiIME-Settings.exe)
// Zero-dependency Win32 C++17 / Per-Monitor DPI v2 / Common Controls v6.
// Manages General Input, Smart Correction & Fuzzy Pinyin, Dictionary Import
// (Sogou .scel / Rime .dict.yaml / TSV / Custom Phrases), Appearance,
// Shortcuts & Punctuation, AI Assistant (preview placeholder, locked OFF),
// and Maintenance / Deploy.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include "rime_config_emitter.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace hagemi::ime_settings;

constexpr int kPageCount = 7;
constexpr const wchar_t* kNavLabels[kPageCount] = {
    L"常规输入",
    L"智能纠错与模糊音",
    L"词库与自定义短语",
    L"外观与候选窗",
    L"快捷键与标点",
    L"AI 助手（开发中）",
    L"维护与关于",
};

// Control IDs
constexpr int kIdNavBase = 1000;  // 1000..1006
constexpr int kIdBtnUiTheme = 1050;
constexpr int kIdBtnReset = 1051;
constexpr int kIdBtnSaveApply = 1052;
constexpr int kIdLblBottomStatus = 1053;

// Page 0: General
constexpr int kIdChkDefaultAscii = 1101;
constexpr int kIdChkDefaultFull = 1102;
constexpr int kIdChkDefaultPunct = 1103;
constexpr int kIdCmbShiftL = 1104;
constexpr int kIdCmbShiftR = 1105;
constexpr int kIdChkUserDict = 1106;
constexpr int kIdChkCompletion = 1107;
constexpr int kIdChkContextual = 1108;
constexpr int kIdChkEnglish = 1109;

// Page 1: Smart Correction & Fuzzy
constexpr int kIdChkSmartCorr = 1201;
constexpr int kIdChkFuzzyMaster = 1202;
constexpr int kIdChkFuzzyZhZ = 1203;
constexpr int kIdChkFuzzyChC = 1204;
constexpr int kIdChkFuzzyShS = 1205;
constexpr int kIdChkFuzzyEnEng = 1206;
constexpr int kIdChkFuzzyInIng = 1207;
constexpr int kIdChkFuzzyAnAng = 1208;
constexpr int kIdChkFuzzyNL = 1209;
constexpr int kIdChkFuzzyFH = 1210;
constexpr int kIdChkFuzzyRL = 1211;
constexpr int kIdChkFuzzyIanIang = 1212;
constexpr int kIdChkFuzzyUanUang = 1213;
constexpr int kIdChkFuzzyStrict = 1214;

// Page 2: Dictionaries & Custom Phrases
constexpr int kIdLstDicts = 1301;
constexpr int kIdBtnDictImport = 1302;
constexpr int kIdBtnDictToggle = 1303;
constexpr int kIdBtnDictRemove = 1304;
constexpr int kIdBtnDictExport = 1305;
constexpr int kIdLstPhrases = 1310;
constexpr int kIdEdtPhraseCode = 1311;
constexpr int kIdEdtPhraseText = 1312;
constexpr int kIdEdtPhraseWeight = 1313;
constexpr int kIdBtnPhraseAdd = 1314;
constexpr int kIdBtnPhraseDel = 1315;
constexpr int kIdBtnPhraseImport = 1316;
constexpr int kIdBtnPhraseExport = 1317;

// Page 3: Appearance
constexpr int kIdCmbTheme = 1401;
constexpr int kIdCmbLayout = 1402;
constexpr int kIdCmbPageSize = 1403;
constexpr int kIdCmbFontFace = 1404;
constexpr int kIdCmbFontPoint = 1405;
constexpr int kIdCmbCorner = 1406;
constexpr int kIdChkInlinePreedit = 1407;
constexpr int kIdChkWheelPaging = 1408;
constexpr int kIdChkTrayIcon = 1409;

// Page 4: Shortcuts & Punctuation
constexpr int kIdChkPageMinusEq = 1501;
constexpr int kIdChkPageCommaDot = 1502;
constexpr int kIdChkPageBrackets = 1503;
constexpr int kIdChkEnablePhrases = 1504;

// Page 5: AI Preview (disabled placeholders)
constexpr int kIdChkAiMaster = 1601;
constexpr int kIdCmbAiProvider = 1602;
constexpr int kIdEdtAiModel = 1603;
constexpr int kIdEdtAiCtx = 1604;
constexpr int kIdChkAiItemBase = 1610;

// Page 6: Maintenance & About
constexpr int kIdBtnDeployNow = 1701;
constexpr int kIdBtnOpenRimeDir = 1702;
constexpr int kIdBtnOpenWeaselDict = 1703;
constexpr int kIdBtnResetInMaint = 1704;
constexpr int kIdLblRimePath = 1705;

struct UiPalette {
    COLORREF nav_bg;
    COLORREF nav_active_bg;
    COLORREF accent;
    COLORREF content_bg;
    COLORREF bar_bg;
    COLORREF border;
    COLORREF text_main;
    COLORREF text_muted;
    COLORREF status_ok;
    COLORREF status_warn;
    COLORREF status_err;
};

UiPalette get_palette(bool dark) noexcept {
    if (dark) {
        return {
            RGB(0x1E, 0x1A, 0x2B),
            RGB(0x31, 0x28, 0x4A),
            RGB(0xA8, 0x55, 0xF7),
            RGB(0x24, 0x20, 0x33),
            RGB(0x1B, 0x17, 0x26),
            RGB(0x3F, 0x35, 0x59),
            RGB(0xF5, 0xF3, 0xFF),
            RGB(0xB8, 0xAF, 0xD4),
            RGB(0x34, 0xD3, 0x99),
            RGB(0xFB, 0xBF, 0x24),
            RGB(0xF8, 0x71, 0x71),
        };
    }
    return {
        RGB(0xF4, 0xF1, 0xFA),
        RGB(0xE8, 0xDE, 0xFB),
        RGB(0x7C, 0x3A, 0xED),
        RGB(0xFC, 0xFB, 0xFF),
        RGB(0xF1, 0xEE, 0xF8),
        RGB(0xDD, 0xD6, 0xFE),
        RGB(0x1E, 0x18, 0x2E),
        RGB(0x5B, 0x52, 0x70),
        RGB(0x05, 0x96, 0x69),
        RGB(0xB4, 0x53, 0x09),
        RGB(0xDC, 0x26, 0x26),
    };
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty() || s.size() > static_cast<std::size_t>(INT_MAX)) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                      s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                            s.data(), static_cast<int>(s.size()), &out[0], n) != n) {
        return L"";
    }
    return out;
}

std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty() || s.size() > static_cast<std::size_t>(INT_MAX)) return "";
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                      s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(static_cast<std::size_t>(n), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                            s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr) != n) {
        return "";
    }
    return out;
}

std::wstring get_ctrl_text_w(HWND h, int max_chars = 512) {
    if (!h) return L"";
    const int len = GetWindowTextLengthW(h);
    if (len <= 0 || len > max_chars) return L"";
    std::wstring buf(static_cast<std::size_t>(len) + 1U, L'\0');
    const int copied = GetWindowTextW(h, &buf[0], len + 1);
    if (copied <= 0) return L"";
    buf.resize(static_cast<std::size_t>(copied));
    return buf;
}

bool is_elevated_or_system() noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return true;
    TOKEN_ELEVATION elev{};
    DWORD n = 0;
    const bool elevated =
        GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &n) &&
        n == sizeof(elev) && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

fs::path resolve_default_rime_dir() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) || !raw) {
        return {};
    }
    fs::path dir = fs::path(raw) / L"HagemiIME" / L"Rime";
    CoTaskMemFree(raw);
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

struct LaunchOptions {
    fs::path rime_dir;
    bool explicit_dir = false;
    bool no_deploy = false;
};

LaunchOptions parse_launch_options() {
    LaunchOptions opts;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return opts;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg(argv[i]);
        if (arg == L"--rime-dir" && i + 1 < argc) {
            opts.rime_dir = fs::path(argv[++i]);
            opts.explicit_dir = true;
        } else if (arg == L"--no-deploy") {
            opts.no_deploy = true;
        }
    }
    LocalFree(argv);
    return opts;
}

fs::path own_exe_dir() {
    wchar_t buf[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    if (n == 0 || n >= 32768) return {};
    return fs::path(std::wstring(buf, n)).parent_path();
}

fs::path find_companion_exe(const wchar_t* exe_name) {
    const fs::path base = own_exe_dir();
    if (base.empty()) return {};
    const std::array<fs::path, 3> candidates = {{
        base / exe_name,
        base.parent_path() / L"x64" / exe_name,
        fs::path(L"C:\\Program Files\\HagemiIME\\x64") / exe_name,
    }};
    std::error_code ec;
    for (const auto& p : candidates) {
        if (!p.empty() && fs::is_regular_file(p, ec) && !ec && !io_detail::is_reparse_or_symlink(p)) {
            return p;
        }
    }
    return {};
}

bool run_silent_process(const fs::path& exe, const std::wstring& args, DWORD timeout_ms) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    const std::wstring cwd = exe.parent_path().wstring();
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi)) {
        return false;
    }
    const DWORD wait = WaitForSingleObject(pi.hProcess, timeout_ms);
    DWORD code = 1;
    const bool ok = (wait == WAIT_OBJECT_0) && GetExitCodeProcess(pi.hProcess, &code) && (code == 0);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ok;
}

enum class StatusKind { Neutral, Ok, Warn, Error };

struct AppState {
    LaunchOptions opts;
    ImeSettingsManager manager;
    HWND hwnd = nullptr;
    UINT dpi = 96;
    bool dark_ui = false;
    bool dirty = false;
    bool updating_ui = false;
    int active_page = 0;
    StatusKind status_kind = StatusKind::Neutral;

    HFONT font_title = nullptr;
    HFONT font_section = nullptr;
    HFONT font_body = nullptr;
    HFONT font_small = nullptr;
    HBRUSH br_nav = nullptr;
    HBRUSH br_content = nullptr;
    HBRUSH br_bar = nullptr;

    std::array<HWND, kPageCount> nav_buttons{};
    std::array<std::vector<HWND>, kPageCount> page_ctrls{};
    HWND lbl_status = nullptr;

    explicit AppState(LaunchOptions o)
        : opts(std::move(o)), manager(opts.rime_dir) {}

    ~AppState() {
        destroy_gdi();
    }

    int S(int px) const noexcept {
        return MulDiv(px, static_cast<int>(dpi), 96);
    }

    void destroy_brushes() {
        if (br_nav) { DeleteObject(br_nav); br_nav = nullptr; }
        if (br_content) { DeleteObject(br_content); br_content = nullptr; }
        if (br_bar) { DeleteObject(br_bar); br_bar = nullptr; }
    }

    void destroy_gdi() {
        if (font_title) { DeleteObject(font_title); font_title = nullptr; }
        if (font_section) { DeleteObject(font_section); font_section = nullptr; }
        if (font_body) { DeleteObject(font_body); font_body = nullptr; }
        if (font_small) { DeleteObject(font_small); font_small = nullptr; }
        destroy_brushes();
    }

    void rebuild_brushes() {
        destroy_brushes();
        const auto pal = get_palette(dark_ui);
        br_nav = CreateSolidBrush(pal.nav_bg);
        br_content = CreateSolidBrush(pal.content_bg);
        br_bar = CreateSolidBrush(pal.bar_bg);
    }

    void rebuild_gdi() {
        destroy_gdi();
        auto mk_font = [&](int px, int weight) -> HFONT {
            return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        };
        font_title = mk_font(19, FW_SEMIBOLD);
        font_section = mk_font(14, FW_SEMIBOLD);
        font_body = mk_font(13, FW_NORMAL);
        font_small = mk_font(12, FW_NORMAL);
        rebuild_brushes();
    }

    void set_status(const std::wstring& msg, StatusKind kind) {
        status_kind = kind;
        if (lbl_status) {
            SetWindowTextW(lbl_status, msg.c_str());
            InvalidateRect(lbl_status, nullptr, TRUE);
        }
    }

    void mark_dirty() {
        dirty = true;
        set_status(L"有未保存的设置更改，点击右下角「保存并立即应用」生效。", StatusKind::Warn);
    }
};

UINT query_window_dpi(HWND hwnd) noexcept {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        FARPROC raw_proc = GetProcAddress(u32, "GetDpiForWindow");
        GetDpiForWindowFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(raw_proc), "function pointer size mismatch");
        if (raw_proc) {
            std::memcpy(&fn, &raw_proc, sizeof(fn));
            const UINT d = fn(hwnd);
            if (d >= 72U && d <= 480U) return d;
        }
    }
    HDC hdc = GetDC(hwnd);
    UINT d = 96U;
    if (hdc) {
        d = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
        ReleaseDC(hwnd, hdc);
    }
    return d ? d : 96U;
}

HWND add_ctrl(AppState* st, int page, DWORD ex, LPCWSTR cls, LPCWSTR text, DWORD style,
              int x, int y, int w, int h, int id, HFONT font = nullptr) {
    HWND ctrl = CreateWindowExW(
        ex, cls, text, style | WS_CHILD | (page < 0 || page == 0 ? WS_VISIBLE : 0),
        st->S(x), st->S(y), st->S(w), st->S(h),
        st->hwnd, id >= 0 ? reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)) : nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (ctrl) {
        SendMessageW(ctrl, WM_SETFONT,
                     reinterpret_cast<WPARAM>(font ? font : st->font_body), FALSE);
        if (page >= 0 && page < kPageCount) {
            st->page_ctrls[static_cast<std::size_t>(page)].push_back(ctrl);
        }
    }
    return ctrl;
}

void set_check(HWND parent, int id, bool checked) {
    SendDlgItemMessageW(parent, id, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

bool get_check(HWND parent, int id) {
    return SendDlgItemMessageW(parent, id, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void update_fuzzy_children_enabled(AppState* st) {
    const BOOL en = st->manager.settings().fuzzy_enabled ? TRUE : FALSE;
    for (int id = kIdChkFuzzyZhZ; id <= kIdChkFuzzyStrict; ++id) {
        if (HWND h = GetDlgItem(st->hwnd, id)) {
            EnableWindow(h, en);
        }
    }
}

void refresh_dict_list(AppState* st) {
    HWND lst = GetDlgItem(st->hwnd, kIdLstDicts);
    if (!lst) return;
    const int prev = static_cast<int>(SendMessageW(lst, LB_GETCURSEL, 0, 0));
    SendMessageW(lst, LB_RESETCONTENT, 0, 0);
    for (const auto& rec : st->manager.settings().imported_dicts) {
        std::wstring fmt = L"文本";
        if (rec.format == DictSourceFormat::SogouScel) fmt = L"搜狗 .scel";
        else if (rec.format == DictSourceFormat::RimeDictYaml) fmt = L"Rime YAML";
        else if (rec.format == DictSourceFormat::CustomPhraseText) fmt = L"短语";
        const std::wstring line = (rec.enabled ? L"[已启用] " : L"[已停用] ") +
                                  utf8_to_wide(rec.display_name) + L"  (" +
                                  std::to_wstring(rec.entry_count) + L" 条 · " + fmt + L")";
        SendMessageW(lst, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
    }
    const int count = static_cast<int>(st->manager.settings().imported_dicts.size());
    if (count > 0) {
        SendMessageW(lst, LB_SETCURSEL, (prev >= 0 && prev < count) ? prev : 0, 0);
    }
}

void refresh_phrase_list(AppState* st) {
    HWND lst = GetDlgItem(st->hwnd, kIdLstPhrases);
    if (!lst) return;
    const int prev = static_cast<int>(SendMessageW(lst, LB_GETCURSEL, 0, 0));
    SendMessageW(lst, LB_RESETCONTENT, 0, 0);
    for (const auto& p : st->manager.custom_phrases()) {
        const std::wstring line = utf8_to_wide(p.code) + L"   →   " +
                                  utf8_to_wide(p.text) + L"   (权重 " +
                                  std::to_wstring(p.weight) + L")";
        SendMessageW(lst, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
    }
    const int count = static_cast<int>(st->manager.custom_phrases().size());
    if (count > 0) {
        SendMessageW(lst, LB_SETCURSEL, (prev >= 0 && prev < count) ? prev : 0, 0);
    }
}

void sync_ui_from_settings(AppState* st) {
    st->updating_ui = true;
    const auto& s = st->manager.settings();

    // Page 0: General
    set_check(st->hwnd, kIdChkDefaultAscii, s.default_ascii_mode);
    set_check(st->hwnd, kIdChkDefaultFull, s.default_full_shape);
    set_check(st->hwnd, kIdChkDefaultPunct, s.default_ascii_punct);
    SendDlgItemMessageW(st->hwnd, kIdCmbShiftL, CB_SETCURSEL, static_cast<WPARAM>(s.shift_l_action), 0);
    SendDlgItemMessageW(st->hwnd, kIdCmbShiftR, CB_SETCURSEL, static_cast<WPARAM>(s.shift_r_action), 0);
    set_check(st->hwnd, kIdChkUserDict, s.enable_user_dict);
    set_check(st->hwnd, kIdChkCompletion, s.enable_completion);
    set_check(st->hwnd, kIdChkContextual, s.contextual_suggestions);
    set_check(st->hwnd, kIdChkEnglish, s.enable_english_fallback);

    // Page 1: Smart Correction & Fuzzy
    set_check(st->hwnd, kIdChkSmartCorr, s.enable_smart_correction);
    set_check(st->hwnd, kIdChkFuzzyMaster, s.fuzzy_enabled);
    set_check(st->hwnd, kIdChkFuzzyZhZ, s.fuzzy_zh_z);
    set_check(st->hwnd, kIdChkFuzzyChC, s.fuzzy_ch_c);
    set_check(st->hwnd, kIdChkFuzzyShS, s.fuzzy_sh_s);
    set_check(st->hwnd, kIdChkFuzzyEnEng, s.fuzzy_en_eng);
    set_check(st->hwnd, kIdChkFuzzyInIng, s.fuzzy_in_ing);
    set_check(st->hwnd, kIdChkFuzzyAnAng, s.fuzzy_an_ang);
    set_check(st->hwnd, kIdChkFuzzyNL, s.fuzzy_n_l);
    set_check(st->hwnd, kIdChkFuzzyFH, s.fuzzy_f_h);
    set_check(st->hwnd, kIdChkFuzzyRL, s.fuzzy_r_l);
    set_check(st->hwnd, kIdChkFuzzyIanIang, s.fuzzy_ian_iang);
    set_check(st->hwnd, kIdChkFuzzyUanUang, s.fuzzy_uan_uang);
    set_check(st->hwnd, kIdChkFuzzyStrict, s.fuzzy_phrase_only_strict);
    update_fuzzy_children_enabled(st);

    // Page 2: Dicts & Phrases
    refresh_dict_list(st);
    refresh_phrase_list(st);

    // Page 3: Appearance
    SendDlgItemMessageW(st->hwnd, kIdCmbTheme, CB_SETCURSEL, static_cast<WPARAM>(s.theme), 0);
    SendDlgItemMessageW(st->hwnd, kIdCmbLayout, CB_SETCURSEL, s.horizontal_candidates ? 0 : 1, 0);
    SendDlgItemMessageW(st->hwnd, kIdCmbPageSize, CB_SETCURSEL,
                        static_cast<WPARAM>(s.page_size - kMinPageSize), 0);
    const std::wstring wf = utf8_to_wide(s.font_face);
    const LRESULT fidx = SendDlgItemMessageW(st->hwnd, kIdCmbFontFace, CB_FINDSTRINGEXACT,
                                             static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(wf.c_str()));
    SendDlgItemMessageW(st->hwnd, kIdCmbFontFace, CB_SETCURSEL, fidx >= 0 ? static_cast<WPARAM>(fidx) : 0, 0);
    SendDlgItemMessageW(st->hwnd, kIdCmbFontPoint, CB_SETCURSEL,
                        static_cast<WPARAM>(s.font_point - kMinFontPoint), 0);
    static constexpr std::array<std::uint32_t, 6> kCorners = {{0U, 4U, 6U, 8U, 12U, 16U}};
    WPARAM csel = 3;
    for (std::size_t i = 0; i < kCorners.size(); ++i) {
        if (kCorners[i] == s.corner_radius) { csel = static_cast<WPARAM>(i); break; }
    }
    SendDlgItemMessageW(st->hwnd, kIdCmbCorner, CB_SETCURSEL, csel, 0);
    set_check(st->hwnd, kIdChkInlinePreedit, s.inline_preedit);
    set_check(st->hwnd, kIdChkWheelPaging, s.paging_on_scroll);
    set_check(st->hwnd, kIdChkTrayIcon, s.display_tray_icon);

    // Page 4: Shortcuts
    set_check(st->hwnd, kIdChkPageMinusEq, s.paging_minus_equal);
    set_check(st->hwnd, kIdChkPageCommaDot, s.paging_comma_period);
    set_check(st->hwnd, kIdChkPageBrackets, s.paging_brackets);
    set_check(st->hwnd, kIdChkEnablePhrases, s.enable_custom_phrases);

    // Page 6: Path label
    const std::wstring path_lbl = L"用户配置目录：" + st->manager.rime_dir().wstring();
    SetDlgItemTextW(st->hwnd, kIdLblRimePath, path_lbl.c_str());

    st->updating_ui = false;
}

void sync_settings_from_ui(AppState* st) {
    if (st->updating_ui) return;
    auto& s = st->manager.mutable_settings();

    s.default_ascii_mode = get_check(st->hwnd, kIdChkDefaultAscii);
    s.default_full_shape = get_check(st->hwnd, kIdChkDefaultFull);
    s.default_ascii_punct = get_check(st->hwnd, kIdChkDefaultPunct);
    const int sl = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbShiftL, CB_GETCURSEL, 0, 0));
    const int sr = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbShiftR, CB_GETCURSEL, 0, 0));
    if (sl >= 0 && sl <= 4) s.shift_l_action = static_cast<ShiftAction>(sl);
    if (sr >= 0 && sr <= 4) s.shift_r_action = static_cast<ShiftAction>(sr);
    s.enable_user_dict = get_check(st->hwnd, kIdChkUserDict);
    s.enable_completion = get_check(st->hwnd, kIdChkCompletion);
    s.contextual_suggestions = get_check(st->hwnd, kIdChkContextual);
    s.enable_english_fallback = get_check(st->hwnd, kIdChkEnglish);

    s.enable_smart_correction = get_check(st->hwnd, kIdChkSmartCorr);
    s.fuzzy_enabled = get_check(st->hwnd, kIdChkFuzzyMaster);
    s.fuzzy_zh_z = get_check(st->hwnd, kIdChkFuzzyZhZ);
    s.fuzzy_ch_c = get_check(st->hwnd, kIdChkFuzzyChC);
    s.fuzzy_sh_s = get_check(st->hwnd, kIdChkFuzzyShS);
    s.fuzzy_en_eng = get_check(st->hwnd, kIdChkFuzzyEnEng);
    s.fuzzy_in_ing = get_check(st->hwnd, kIdChkFuzzyInIng);
    s.fuzzy_an_ang = get_check(st->hwnd, kIdChkFuzzyAnAng);
    s.fuzzy_n_l = get_check(st->hwnd, kIdChkFuzzyNL);
    s.fuzzy_f_h = get_check(st->hwnd, kIdChkFuzzyFH);
    s.fuzzy_r_l = get_check(st->hwnd, kIdChkFuzzyRL);
    s.fuzzy_ian_iang = get_check(st->hwnd, kIdChkFuzzyIanIang);
    s.fuzzy_uan_uang = get_check(st->hwnd, kIdChkFuzzyUanUang);
    s.fuzzy_phrase_only_strict = get_check(st->hwnd, kIdChkFuzzyStrict);
    update_fuzzy_children_enabled(st);

    const int th = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbTheme, CB_GETCURSEL, 0, 0));
    if (th >= 0 && th <= 4) s.theme = static_cast<CandidateTheme>(th);
    s.horizontal_candidates = (SendDlgItemMessageW(st->hwnd, kIdCmbLayout, CB_GETCURSEL, 0, 0) != 1);
    const int ps = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbPageSize, CB_GETCURSEL, 0, 0));
    if (ps >= 0 && ps <= static_cast<int>(kMaxPageSize - kMinPageSize)) {
        s.page_size = kMinPageSize + static_cast<std::uint32_t>(ps);
    }
    const int fi = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbFontFace, CB_GETCURSEL, 0, 0));
    if (fi >= 0) {
        wchar_t fbuf[128]{};
        if (SendDlgItemMessageW(st->hwnd, kIdCmbFontFace, CB_GETLBTEXT,
                                static_cast<WPARAM>(fi), reinterpret_cast<LPARAM>(fbuf)) > 0) {
            const std::string utf8f = wide_to_utf8(fbuf);
            if (is_safe_font_face(utf8f)) s.font_face = utf8f;
        }
    }
    const int fp = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbFontPoint, CB_GETCURSEL, 0, 0));
    if (fp >= 0 && fp <= static_cast<int>(kMaxFontPoint - kMinFontPoint)) {
        s.font_point = kMinFontPoint + static_cast<std::uint32_t>(fp);
    }
    static constexpr std::array<std::uint32_t, 6> kCorners = {{0U, 4U, 6U, 8U, 12U, 16U}};
    const int ci = static_cast<int>(SendDlgItemMessageW(st->hwnd, kIdCmbCorner, CB_GETCURSEL, 0, 0));
    if (ci >= 0 && ci < static_cast<int>(kCorners.size())) {
        s.corner_radius = kCorners[static_cast<std::size_t>(ci)];
    }
    s.inline_preedit = get_check(st->hwnd, kIdChkInlinePreedit);
    s.paging_on_scroll = get_check(st->hwnd, kIdChkWheelPaging);
    s.display_tray_icon = get_check(st->hwnd, kIdChkTrayIcon);

    s.paging_minus_equal = get_check(st->hwnd, kIdChkPageMinusEq);
    s.paging_comma_period = get_check(st->hwnd, kIdChkPageCommaDot);
    s.paging_brackets = get_check(st->hwnd, kIdChkPageBrackets);
    s.enable_custom_phrases = get_check(st->hwnd, kIdChkEnablePhrases);

    // AI features stay strictly locked OFF in this phase
    s.ai_preview_master_enabled = false;
    st->mark_dirty();
}

void switch_page(AppState* st, int target) {
    if (target < 0 || target >= kPageCount || target == st->active_page) return;
    SendMessageW(st->hwnd, WM_SETREDRAW, FALSE, 0);
    for (HWND h : st->page_ctrls[static_cast<std::size_t>(st->active_page)]) {
        ShowWindow(h, SW_HIDE);
    }
    st->active_page = target;
    for (HWND h : st->page_ctrls[static_cast<std::size_t>(st->active_page)]) {
        ShowWindow(h, SW_SHOW);
    }
    SendMessageW(st->hwnd, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(st->hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

bool pick_open_file(HWND owner, LPCWSTR filter, fs::path& out_path) {
    wchar_t file_buf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    out_path = fs::path(file_buf);
    return true;
}

bool pick_save_file(HWND owner, LPCWSTR filter, LPCWSTR def_name, LPCWSTR def_ext, fs::path& out_path) {
    wchar_t file_buf[4096]{};
    if (def_name) {
        std::size_t i = 0U;
        while (i < 4000U && def_name[i] != L'\0') {
            file_buf[i] = def_name[i];
            ++i;
        }
        file_buf[i] = L'\0';
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return false;
    out_path = fs::path(file_buf);
    return true;
}

void trigger_deploy_now(AppState* st, bool after_save) {
    if (st->opts.no_deploy) {
        st->set_status(after_save ? L"配置已原子保存（离线模式，未调用外部部署器）。"
                                  : L"当前为离线模式（--no-deploy），跳过重新部署。",
                       StatusKind::Ok);
        return;
    }
    const fs::path launcher = find_companion_exe(L"HagemiIME-Launcher.exe");
    if (!launcher.empty()) {
        st->set_status(L"正在重新部署词库与配置，请稍候...", StatusKind::Neutral);
        UpdateWindow(st->hwnd);
        if (run_silent_process(launcher, L"--deploy --quiet", 120000)) {
            st->set_status(L"已保存并完成 Rime 词库重新部署，新设置已即时生效！", StatusKind::Ok);
        } else {
            st->set_status(L"配置已保存到磁盘，但调用 HagemiIME-Launcher 重新部署未成功，请稍后重试。", StatusKind::Warn);
        }
        return;
    }
    const fs::path deployer = find_companion_exe(L"WeaselDeployer.exe");
    if (!deployer.empty()) {
        st->set_status(L"正在调用 WeaselDeployer 重新部署，请稍候...", StatusKind::Neutral);
        UpdateWindow(st->hwnd);
        if (run_silent_process(deployer, L"/deploy", 120000)) {
            st->set_status(L"已保存并完成词库重新部署，新设置已即时生效！", StatusKind::Ok);
        } else {
            st->set_status(L"配置已保存，但 WeaselDeployer 返回异常，请手动重新部署。", StatusKind::Warn);
        }
        return;
    }
    st->set_status(L"配置已原子写入 Rime 目录（未检测到已安装部署程序，请在输入法菜单手动重新部署）。", StatusKind::Warn);
}

void build_all_pages(AppState* st) {
    const int X = 232;  // Right pane start X

    // Brand header on left sidebar
    add_ctrl(st, -1, 0, L"STATIC", L"Hagemi IME", WS_VISIBLE, 20, 18, 170, 26, -1, st->font_title);
    add_ctrl(st, -1, 0, L"STATIC", L"输入法设置中心", WS_VISIBLE, 20, 46, 170, 20, -1, st->font_small);

    for (int i = 0; i < kPageCount; ++i) {
        st->nav_buttons[static_cast<std::size_t>(i)] = add_ctrl(
            st, -1, 0, L"BUTTON", kNavLabels[i], WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
            12, 82 + i * 44, 186, 38, kIdNavBase + i, st->font_body);
    }

    add_ctrl(st, -1, 0, L"BUTTON", L"切换浅/暗界面", WS_VISIBLE | BS_PUSHBUTTON,
             20, 536, 170, 32, kIdBtnUiTheme, st->font_body);

    // Bottom action bar
    st->lbl_status = add_ctrl(st, -1, 0, L"STATIC", L"就绪。", WS_VISIBLE,
                              20, 600, 580, 24, kIdLblBottomStatus, st->font_body);
    add_ctrl(st, -1, 0, L"BUTTON", L"恢复默认", WS_VISIBLE | BS_PUSHBUTTON,
             626, 594, 110, 34, kIdBtnReset, st->font_body);
    add_ctrl(st, -1, 0, L"BUTTON", L"保存并立即应用", WS_VISIBLE | BS_DEFPUSHBUTTON,
             750, 594, 178, 34, kIdBtnSaveApply, st->font_section);

    // =========================================================================
    // Page 0: General Input
    // =========================================================================
    add_ctrl(st, 0, 0, L"STATIC", L"常规输入设置", 0, X, 20, 400, 28, -1, st->font_title);
    add_ctrl(st, 0, 0, L"STATIC", L"初始状态", 0, X, 62, 300, 22, -1, st->font_section);
    add_ctrl(st, 0, 0, L"BUTTON", L"初始默认英文模式（ascii_mode）", BS_AUTOCHECKBOX, X, 92, 340, 24, kIdChkDefaultAscii);
    add_ctrl(st, 0, 0, L"BUTTON", L"初始默认全角字符（full_shape）", BS_AUTOCHECKBOX, X, 122, 340, 24, kIdChkDefaultFull);
    add_ctrl(st, 0, 0, L"BUTTON", L"初始默认英文标点（ascii_punct）", BS_AUTOCHECKBOX, X, 152, 340, 24, kIdChkDefaultPunct);

    add_ctrl(st, 0, 0, L"STATIC", L"中英文切换键（Shift）", 0, X, 198, 300, 22, -1, st->font_section);
    add_ctrl(st, 0, 0, L"STATIC", L"左 Shift 行为：", 0, X, 232, 120, 22, -1);
    HWND cmb_sl = add_ctrl(st, 0, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, X + 124, 228, 250, 160, kIdCmbShiftL);
    add_ctrl(st, 0, 0, L"STATIC", L"右 Shift 行为：", 0, X, 268, 120, 22, -1);
    HWND cmb_sr = add_ctrl(st, 0, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, X + 124, 264, 250, 160, kIdCmbShiftR);
    static constexpr const wchar_t* kShiftItems[] = {
        L"上屏已输入字母并切英文 (commit_code)",
        L"上屏首选中文并切英文 (commit_text)",
        L"进入行内临时英文模式 (inline_ascii)",
        L"清空当前编码并切英文 (clear)",
        L"禁用该键切换 (noop)",
    };
    for (auto item : kShiftItems) {
        SendMessageW(cmb_sl, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        SendMessageW(cmb_sr, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
    }

    add_ctrl(st, 0, 0, L"STATIC", L"智能输入增强", 0, X, 316, 300, 22, -1, st->font_section);
    add_ctrl(st, 0, 0, L"BUTTON", L"启用动态词频与自学习（记录常用词组排序）", BS_AUTOCHECKBOX, X, 346, 460, 24, kIdChkUserDict);
    add_ctrl(st, 0, 0, L"BUTTON", L"启用编码补全预测（未打完音节时提前联想）", BS_AUTOCHECKBOX, X, 376, 460, 24, kIdChkCompletion);
    add_ctrl(st, 0, 0, L"BUTTON", L"启用 Octagram 词级语言模型语境联想（推荐开启）", BS_AUTOCHECKBOX, X, 406, 480, 24, kIdChkContextual);
    add_ctrl(st, 0, 0, L"BUTTON", L"启用中英混输英文词库（长度 >= 4，含 SCOWL 与现代科技词）", BS_AUTOCHECKBOX, X, 436, 520, 24, kIdChkEnglish);

    // =========================================================================
    // Page 1: Smart Correction & Fuzzy Pinyin
    // =========================================================================
    add_ctrl(st, 1, 0, L"STATIC", L"智能纠错与模糊音", 0, X, 20, 400, 28, -1, st->font_title);
    add_ctrl(st, 1, 0, L"STATIC", L"物理键盘纠错（smart 档位 · 默认推荐）", 0, X, 62, 460, 22, -1, st->font_section);
    add_ctrl(st, 1, 0, L"BUTTON", L"启用智能物理纠错（邻键误触如 jaixin→开心 + 6 条零冲突换位如 shiujiao→睡觉）",
             BS_AUTOCHECKBOX, X, 92, 680, 24, kIdChkSmartCorr);
    add_ctrl(st, 1, 0, L"STATIC", L"经真实 librime 1.19.0 395 词 A/B 实测：邻键 Top-10 召回 100%，英文混输零误伤。",
             0, X + 22, 120, 660, 20, -1, st->font_small);

    add_ctrl(st, 1, 0, L"STATIC", L"模糊拼音（精准 fuzz 规则 · 按需勾选）", 0, X, 158, 460, 22, -1, st->font_section);
    add_ctrl(st, 1, 0, L"BUTTON", L"启用模糊音总开关（例如解决 zenjin→震惊、senhuo→生活；标准拼音用户建议关闭）",
             BS_AUTOCHECKBOX, X, 188, 680, 24, kIdChkFuzzyMaster);

    add_ctrl(st, 1, 0, L"STATIC", L"常用平翘舌：", 0, X + 18, 226, 130, 20, -1, st->font_small);
    add_ctrl(st, 1, 0, L"BUTTON", L"z ↔ zh", BS_AUTOCHECKBOX, X + 24, 250, 120, 24, kIdChkFuzzyZhZ);
    add_ctrl(st, 1, 0, L"BUTTON", L"c ↔ ch", BS_AUTOCHECKBOX, X + 160, 250, 120, 24, kIdChkFuzzyChC);
    add_ctrl(st, 1, 0, L"BUTTON", L"s ↔ sh", BS_AUTOCHECKBOX, X + 296, 250, 120, 24, kIdChkFuzzyShS);

    add_ctrl(st, 1, 0, L"STATIC", L"常用前后鼻音（自动保护 ian / uan / yan / wan）：", 0, X + 18, 288, 420, 20, -1, st->font_small);
    add_ctrl(st, 1, 0, L"BUTTON", L"en ↔ eng", BS_AUTOCHECKBOX, X + 24, 312, 130, 24, kIdChkFuzzyEnEng);
    add_ctrl(st, 1, 0, L"BUTTON", L"in ↔ ing", BS_AUTOCHECKBOX, X + 160, 312, 130, 24, kIdChkFuzzyInIng);
    add_ctrl(st, 1, 0, L"BUTTON", L"an ↔ ang（纯韵母）", BS_AUTOCHECKBOX, X + 296, 312, 190, 24, kIdChkFuzzyAnAng);

    add_ctrl(st, 1, 0, L"STATIC", L"可选方言扩展：", 0, X + 18, 352, 200, 20, -1, st->font_small);
    add_ctrl(st, 1, 0, L"BUTTON", L"n ↔ l", BS_AUTOCHECKBOX, X + 24, 376, 110, 24, kIdChkFuzzyNL);
    add_ctrl(st, 1, 0, L"BUTTON", L"f ↔ h", BS_AUTOCHECKBOX, X + 160, 376, 110, 24, kIdChkFuzzyFH);
    add_ctrl(st, 1, 0, L"BUTTON", L"r ↔ l", BS_AUTOCHECKBOX, X + 296, 376, 110, 24, kIdChkFuzzyRL);
    add_ctrl(st, 1, 0, L"BUTTON", L"ian ↔ iang", BS_AUTOCHECKBOX, X + 24, 406, 130, 24, kIdChkFuzzyIanIang);
    add_ctrl(st, 1, 0, L"BUTTON", L"uan ↔ uang", BS_AUTOCHECKBOX, X + 160, 406, 140, 24, kIdChkFuzzyUanUang);

    add_ctrl(st, 1, 0, L"STATIC", L"进阶过滤：", 0, X + 18, 448, 120, 20, -1, st->font_small);
    add_ctrl(st, 1, 0, L"BUTTON", L"仅在词组中启用模糊音（strict_spelling，注意：将禁用单字母如 w/d 直接出单字）",
             BS_AUTOCHECKBOX, X + 24, 472, 660, 24, kIdChkFuzzyStrict);

    // =========================================================================
    // Page 2: Dictionary Import & Custom Phrases
    // =========================================================================
    add_ctrl(st, 2, 0, L"STATIC", L"词库管理与自定义短语", 0, X, 20, 420, 28, -1, st->font_title);
    add_ctrl(st, 2, 0, L"STATIC", L"已导入用户词库包（支持搜狗 .scel / Rime .dict.yaml / TSV / TXT，不污染主词库）",
             0, X, 56, 680, 20, -1, st->font_section);
    add_ctrl(st, 2, WS_EX_CLIENTEDGE, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP,
             X, 82, 540, 150, kIdLstDicts);
    add_ctrl(st, 2, 0, L"BUTTON", L"导入词库...", BS_PUSHBUTTON, X + 554, 82, 136, 32, kIdBtnDictImport);
    add_ctrl(st, 2, 0, L"BUTTON", L"启用 / 停用", BS_PUSHBUTTON, X + 554, 120, 136, 32, kIdBtnDictToggle);
    add_ctrl(st, 2, 0, L"BUTTON", L"导出备份...", BS_PUSHBUTTON, X + 554, 158, 136, 32, kIdBtnDictExport);
    add_ctrl(st, 2, 0, L"BUTTON", L"删除词库", BS_PUSHBUTTON, X + 554, 196, 136, 32, kIdBtnDictRemove);

    add_ctrl(st, 2, 0, L"STATIC", L"自定义短语（如 email → 常用邮箱，固定高优先级置顶）",
             0, X, 250, 620, 22, -1, st->font_section);
    add_ctrl(st, 2, WS_EX_CLIENTEDGE, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP,
             X, 278, 540, 165, kIdLstPhrases);
    add_ctrl(st, 2, 0, L"BUTTON", L"导入短语...", BS_PUSHBUTTON, X + 554, 278, 136, 32, kIdBtnPhraseImport);
    add_ctrl(st, 2, 0, L"BUTTON", L"导出短语...", BS_PUSHBUTTON, X + 554, 316, 136, 32, kIdBtnPhraseExport);
    add_ctrl(st, 2, 0, L"BUTTON", L"删除选中短语", BS_PUSHBUTTON, X + 554, 354, 136, 32, kIdBtnPhraseDel);

    add_ctrl(st, 2, 0, L"STATIC", L"编码：", 0, X, 458, 48, 22, -1);
    HWND edt_code = add_ctrl(st, 2, WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, X + 50, 454, 110, 26, kIdEdtPhraseCode);
    SendMessageW(edt_code, EM_LIMITTEXT, 32, 0);
    add_ctrl(st, 2, 0, L"STATIC", L"短语：", 0, X + 170, 458, 48, 22, -1);
    HWND edt_text = add_ctrl(st, 2, WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, X + 220, 454, 220, 26, kIdEdtPhraseText);
    SendMessageW(edt_text, EM_LIMITTEXT, 128, 0);
    add_ctrl(st, 2, 0, L"STATIC", L"权重：", 0, X + 448, 458, 48, 22, -1);
    HWND edt_w = add_ctrl(st, 2, WS_EX_CLIENTEDGE, L"EDIT", L"100", ES_NUMBER, X + 496, 454, 62, 26, kIdEdtPhraseWeight);
    SendMessageW(edt_w, EM_LIMITTEXT, 5, 0);
    add_ctrl(st, 2, 0, L"BUTTON", L"添加 / 更新", BS_PUSHBUTTON, X + 570, 452, 120, 30, kIdBtnPhraseAdd);
    add_ctrl(st, 2, 0, L"STATIC", L"提示：支持搜狗/微信短语文本（编码,位置=短语）及 Rime 制表符文本。",
             0, X, 494, 660, 20, -1, st->font_small);

    // =========================================================================
    // Page 3: Appearance & Candidate Window
    // =========================================================================
    add_ctrl(st, 3, 0, L"STATIC", L"外观与候选窗设置", 0, X, 20, 400, 28, -1, st->font_title);
    add_ctrl(st, 3, 0, L"STATIC", L"配色主题：", 0, X, 72, 120, 22, -1);
    HWND cmb_th = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 68, 260, 160, kIdCmbTheme);
    for (auto t : {L"跟随系统 Fluent（浅/深自动）", L"Fluent 浅色", L"Fluent 深色", L"哈基米浅紫", L"哈基米暗紫"}) {
        SendMessageW(cmb_th, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
    }

    add_ctrl(st, 3, 0, L"STATIC", L"候选排列：", 0, X, 114, 120, 22, -1);
    HWND cmb_lay = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 110, 260, 100, kIdCmbLayout);
    SendMessageW(cmb_lay, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"横排候选（微软拼音风格）"));
    SendMessageW(cmb_lay, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"竖排候选（经典列表风格）"));

    add_ctrl(st, 3, 0, L"STATIC", L"每页候选数：", 0, X, 156, 120, 22, -1);
    HWND cmb_ps = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 152, 120, 160, kIdCmbPageSize);
    for (std::uint32_t v = kMinPageSize; v <= kMaxPageSize; ++v) {
        const std::wstring s = std::to_wstring(v) + L" 个";
        SendMessageW(cmb_ps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str()));
    }

    add_ctrl(st, 3, 0, L"STATIC", L"候选字体：", 0, X, 198, 120, 22, -1);
    HWND cmb_ff = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 194, 260, 160, kIdCmbFontFace);
    for (auto ff : {L"Microsoft YaHei UI", L"Microsoft YaHei", L"Segoe UI", L"SimSun", L"SimHei", L"KaiTi"}) {
        SendMessageW(cmb_ff, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(ff));
    }

    add_ctrl(st, 3, 0, L"STATIC", L"字体大小：", 0, X, 240, 120, 22, -1);
    HWND cmb_fp = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 236, 120, 180, kIdCmbFontPoint);
    for (std::uint32_t v = kMinFontPoint; v <= kMaxFontPoint; ++v) {
        const std::wstring s = std::to_wstring(v) + L" pt";
        SendMessageW(cmb_fp, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str()));
    }

    add_ctrl(st, 3, 0, L"STATIC", L"窗口圆角：", 0, X, 282, 120, 22, -1);
    HWND cmb_cr = add_ctrl(st, 3, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 130, 278, 120, 160, kIdCmbCorner);
    for (auto cr : {L"0 px (直角)", L"4 px", L"6 px", L"8 px (Fluent)", L"12 px", L"16 px"}) {
        SendMessageW(cmb_cr, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(cr));
    }

    add_ctrl(st, 3, 0, L"STATIC", L"交互偏好", 0, X, 330, 240, 22, -1, st->font_section);
    add_ctrl(st, 3, 0, L"BUTTON", L"在输入框内直接显示拼音（行内预编辑 inline_preedit）", BS_AUTOCHECKBOX, X, 360, 480, 24, kIdChkInlinePreedit);
    add_ctrl(st, 3, 0, L"BUTTON", L"支持鼠标滚轮在候选窗上翻页（paging_on_scroll）", BS_AUTOCHECKBOX, X, 390, 480, 24, kIdChkWheelPaging);
    add_ctrl(st, 3, 0, L"BUTTON", L"在任务栏右下角显示独立托盘图标（display_tray_icon）", BS_AUTOCHECKBOX, X, 420, 480, 24, kIdChkTrayIcon);

    // =========================================================================
    // Page 4: Shortcuts & Punctuation
    // =========================================================================
    add_ctrl(st, 4, 0, L"STATIC", L"快捷键与标点习惯", 0, X, 20, 400, 28, -1, st->font_title);
    add_ctrl(st, 4, 0, L"STATIC", L"候选翻页快捷键", 0, X, 64, 300, 22, -1, st->font_section);
    add_ctrl(st, 4, 0, L"BUTTON", L"使用 减号 / 等号（- / =）翻页", BS_AUTOCHECKBOX, X, 94, 420, 24, kIdChkPageMinusEq);
    add_ctrl(st, 4, 0, L"BUTTON", L"使用 逗号 / 句号（, / .）翻页", BS_AUTOCHECKBOX, X, 124, 420, 24, kIdChkPageCommaDot);
    add_ctrl(st, 4, 0, L"BUTTON", L"使用 左右方括号（[ / ]）翻页", BS_AUTOCHECKBOX, X, 154, 420, 24, kIdChkPageBrackets);

    add_ctrl(st, 4, 0, L"STATIC", L"短语与标点", 0, X, 202, 300, 22, -1, st->font_section);
    add_ctrl(st, 4, 0, L"BUTTON", L"启用自定义短语表（在「词库与自定义短语」页维护）", BS_AUTOCHECKBOX, X, 232, 480, 24, kIdChkEnablePhrases);

    add_ctrl(st, 4, 0, L"STATIC",
             L"内置常用快捷键速查：\r\n"
             L"• Shift：中英文快速切换（可在「常规输入」页调整上屏行为）\r\n"
             L"• Ctrl + .（句号）：中 / 英文标点切换\r\n"
             L"• Shift + Space：半角 / 全角字符切换\r\n"
             L"• u + 笔画（h横 s竖 p撇 n捺 z折）：生僻字笔画反查\r\n"
             L"• < > / [ ]：中文模式下直出《》与【】，无多候选弹窗干扰",
             0, X, 282, 660, 170, -1, st->font_body);

    // =========================================================================
    // Page 5: AI Assistant (Preview Placeholder, Locked OFF)
    // =========================================================================
    add_ctrl(st, 5, 0, L"STATIC", L"AI 智能助手（开发中 · 预览占位）", 0, X, 20, 520, 28, -1, st->font_title);
    add_ctrl(st, 5, 0, L"STATIC",
             L"提示：AI 能力正在分阶段建设中。本页提前规划并展示完整设置入口，当前所有开关均锁定关闭，不收录 API Key，不产生任何网络请求。",
             0, X, 56, 680, 38, -1, st->font_small);

    HWND chk_ai = add_ctrl(st, 5, 0, L"BUTTON", L"启用 AI 智能助手总开关（当前阶段未实现，已锁定关闭）",
                           BS_AUTOCHECKBOX, X, 102, 520, 24, kIdChkAiMaster);
    EnableWindow(chk_ai, FALSE);

    add_ctrl(st, 5, 0, L"STATIC", L"模型服务商：", 0, X, 140, 110, 22, -1);
    HWND cmb_ai = add_ctrl(st, 5, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST, X + 116, 136, 220, 120, kIdCmbAiProvider);
    SendMessageW(cmb_ai, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"本地离线模拟 (mock_local)"));
    SendMessageW(cmb_ai, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"OpenAI 兼容接口"));
    SendMessageW(cmb_ai, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Gemini API"));
    SendMessageW(cmb_ai, CB_SETCURSEL, 0, 0);
    EnableWindow(cmb_ai, FALSE);

    add_ctrl(st, 5, 0, L"STATIC", L"模型 ID：", 0, X + 360, 140, 76, 22, -1);
    HWND edt_m = add_ctrl(st, 5, WS_EX_CLIENTEDGE, L"EDIT", L"（上线后配置）", ES_READONLY, X + 440, 136, 240, 24, kIdEdtAiModel);
    EnableWindow(edt_m, FALSE);

    add_ctrl(st, 5, 0, L"STATIC", L"规划中的 AI 功能模块：", 0, X, 182, 300, 22, -1, st->font_section);
    const auto& phs = get_ai_feature_placeholders();
    int py = 212;
    for (std::size_t i = 0; i < phs.size(); ++i) {
        const std::wstring title = utf8_to_wide(std::string(phs[i].title_zh) + "  [" + phs[i].badge_zh + "]");
        HWND chk = add_ctrl(st, 5, 0, L"BUTTON", title.c_str(), BS_AUTOCHECKBOX,
                            X + 6, py, 670, 22, kIdChkAiItemBase + static_cast<int>(i));
        EnableWindow(chk, FALSE);
        const std::wstring desc = utf8_to_wide(phs[i].description_zh);
        add_ctrl(st, 5, 0, L"STATIC", desc.c_str(), 0, X + 28, py + 23, 650, 20, -1, st->font_small);
        py += 50;
    }

    // =========================================================================
    // Page 6: Maintenance & About
    // =========================================================================
    add_ctrl(st, 6, 0, L"STATIC", L"维护与关于", 0, X, 20, 400, 28, -1, st->font_title);
    add_ctrl(st, 6, 0, L"STATIC", L"引擎与数据栈", 0, X, 64, 300, 22, -1, st->font_section);
    add_ctrl(st, 6, 0, L"STATIC",
             L"• 产品名称：Hagemi IME（哈基米中文输入法） · GPL-3.0 开源\r\n"
             L"• 核心引擎：Weasel 0.18.0 TSF + librime 1.19.0 + librime-octagram\r\n"
             L"• 默认方案：hagemi_pinyin_simp（原生简体 + 40MB 词级语法模型 + 225 现代词 + SCOWL 英文 + smart 智能纠错）",
             0, X, 94, 670, 74, -1);

    add_ctrl(st, 6, 0, L"STATIC", L"用户配置目录：", 0, X, 180, 670, 24, kIdLblRimePath, st->font_small);

    add_ctrl(st, 6, 0, L"STATIC", L"快捷维护操作", 0, X, 224, 300, 22, -1, st->font_section);
    add_ctrl(st, 6, 0, L"BUTTON", L"立即重新部署词库", BS_PUSHBUTTON, X, 256, 190, 34, kIdBtnDeployNow);
    add_ctrl(st, 6, 0, L"BUTTON", L"打开用户配置目录", BS_PUSHBUTTON, X + 206, 256, 190, 34, kIdBtnOpenRimeDir);
    add_ctrl(st, 6, 0, L"BUTTON", L"用户词典管理（导出/同步）", BS_PUSHBUTTON, X + 412, 256, 220, 34, kIdBtnOpenWeaselDict);
    add_ctrl(st, 6, 0, L"BUTTON", L"恢复全部默认设置（保留已导入词库）", BS_PUSHBUTTON, X, 306, 280, 34, kIdBtnResetInMaint);
}

void draw_nav_button(const AppState* st, const DRAWITEMSTRUCT* dis) {
    const int idx = static_cast<int>(dis->CtlID) - kIdNavBase;
    const bool active = (idx == st->active_page);
    const auto pal = get_palette(st->dark_ui);

    HBRUSH bg = CreateSolidBrush(active ? pal.nav_active_bg : pal.nav_bg);
    FillRect(dis->hDC, &dis->rcItem, bg);
    DeleteObject(bg);

    if (active) {
        RECT bar = dis->rcItem;
        bar.right = bar.left + st->S(4);
        bar.top += st->S(6);
        bar.bottom -= st->S(6);
        HBRUSH acc = CreateSolidBrush(pal.accent);
        FillRect(dis->hDC, &bar, acc);
        DeleteObject(acc);
    }

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, active ? pal.accent : pal.text_main);
    HGDIOBJ old_font = SelectObject(dis->hDC, active ? st->font_section : st->font_body);
    RECT tr = dis->rcItem;
    tr.left += st->S(16);
    if (idx >= 0 && idx < kPageCount) {
        DrawTextW(dis->hDC, kNavLabels[idx], -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dis->hDC, old_font);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<AppState*>(cs->lpCreateParams);
            if (!st) return -1;
            st->hwnd = hwnd;
            st->dpi = query_window_dpi(hwnd);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->rebuild_gdi();

            // Resize outer window to DPI-scaled 960x660 client area
            RECT wr{0, 0, st->S(952), st->S(644)};
            AdjustWindowRectEx(&wr, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE, 0);
            const int ww = wr.right - wr.left;
            const int wh = wr.bottom - wr.top;
            const int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
            const int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
            SetWindowPos(hwnd, nullptr, sx > 0 ? sx : 40, sy > 0 ? sy : 40, ww, wh, SWP_NOZORDER);

            build_all_pages(st);
            const auto load_st = st->manager.load();
            sync_ui_from_settings(st);
            if (load_st == ImeSettingsStatus::Ok) {
                st->set_status(L"已加载当前输入法设置。", StatusKind::Ok);
            } else if (load_st == ImeSettingsStatus::MissingFile) {
                st->set_status(L"首次运行：已载入默认推荐配置（smart 纠错已开启）。", StatusKind::Neutral);
            } else {
                st->set_status(L"读取原配置异常，已安全回退至默认设置。", StatusKind::Warn);
            }
            return 0;
        }
        case WM_DRAWITEM: {
            if (!st) break;
            auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            if (dis->CtlID >= static_cast<UINT>(kIdNavBase) &&
                dis->CtlID < static_cast<UINT>(kIdNavBase + kPageCount)) {
                draw_nav_button(st, dis);
                return TRUE;
            }
            break;
        }
        case WM_ERASEBKGND: {
            if (!st) break;
            HDC hdc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int nav_w = st->S(210);
            const int bar_h = st->S(62);
            RECT r_nav{0, 0, nav_w, rc.bottom - bar_h};
            RECT r_content{nav_w, 0, rc.right, rc.bottom - bar_h};
            RECT r_bar{0, rc.bottom - bar_h, rc.right, rc.bottom};
            FillRect(hdc, &r_nav, st->br_nav);
            FillRect(hdc, &r_content, st->br_content);
            FillRect(hdc, &r_bar, st->br_bar);

            const auto pal = get_palette(st->dark_ui);
            HPEN pen = CreatePen(PS_SOLID, 1, pal.border);
            HGDIOBJ old = SelectObject(hdc, pen);
            MoveToEx(hdc, nav_w, 0, nullptr);
            LineTo(hdc, nav_w, rc.bottom - bar_h);
            MoveToEx(hdc, 0, rc.bottom - bar_h, nullptr);
            LineTo(hdc, rc.right, rc.bottom - bar_h);
            SelectObject(hdc, old);
            DeleteObject(pen);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (!st) break;
            HDC hdc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            const int cid = GetDlgCtrlID(ctrl);
            const auto pal = get_palette(st->dark_ui);

            RECT cr{};
            GetWindowRect(ctrl, &cr);
            POINT pt{cr.left, cr.top};
            ScreenToClient(hwnd, &pt);
            RECT client{};
            GetClientRect(hwnd, &client);

            HBRUSH br = st->br_content;
            COLORREF bk = pal.content_bg;
            if (pt.y >= client.bottom - st->S(62)) {
                br = st->br_bar;
                bk = pal.bar_bg;
            } else if (pt.x < st->S(210)) {
                br = st->br_nav;
                bk = pal.nav_bg;
            }
            SetBkColor(hdc, bk);
            if (cid == kIdLblBottomStatus) {
                COLORREF fg = pal.text_main;
                if (st->status_kind == StatusKind::Ok) fg = pal.status_ok;
                else if (st->status_kind == StatusKind::Warn) fg = pal.status_warn;
                else if (st->status_kind == StatusKind::Error) fg = pal.status_err;
                SetTextColor(hdc, fg);
            } else {
                SetTextColor(hdc, IsWindowEnabled(ctrl) ? pal.text_main : pal.text_muted);
            }
            return reinterpret_cast<LRESULT>(br);
        }
        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);

            if (id >= kIdNavBase && id < kIdNavBase + kPageCount && code == BN_CLICKED) {
                switch_page(st, id - kIdNavBase);
                return 0;
            }
            if (id == kIdBtnUiTheme && code == BN_CLICKED) {
                st->dark_ui = !st->dark_ui;
                st->rebuild_brushes();
                RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
                return 0;
            }
            if ((id == kIdBtnReset || id == kIdBtnResetInMaint) && code == BN_CLICKED) {
                st->manager.reset_to_defaults(true);
                sync_ui_from_settings(st);
                st->mark_dirty();
                st->set_status(L"已重置为默认推荐设置（已导入词库已保留），点击「保存并立即应用」生效。", StatusKind::Warn);
                return 0;
            }
            if (id == kIdBtnSaveApply && code == BN_CLICKED) {
                sync_settings_from_ui(st);
                const auto res = st->manager.save_and_emit_rime_files();
                if (!res.ok) {
                    st->set_status(utf8_to_wide(res.message_zh), StatusKind::Error);
                    return 0;
                }
                st->dirty = false;
                trigger_deploy_now(st, true);
                return 0;
            }

            // Dictionary actions
            if (id == kIdBtnDictImport && code == BN_CLICKED) {
                fs::path picked;
                const wchar_t filter[] =
                    L"支持的所有词库 (*.scel;*.dict.yaml;*.txt;*.tsv)\0*.scel;*.dict.yaml;*.txt;*.tsv\0"
                    L"搜狗细胞词库 (*.scel)\0*.scel\0"
                    L"Rime 词库 (*.dict.yaml)\0*.dict.yaml\0"
                    L"文本词库/短语 (*.txt;*.tsv)\0*.txt;*.tsv\0"
                    L"所有文件 (*.*)\0*.*\0";
                if (pick_open_file(hwnd, filter, picked)) {
                    const auto imp = st->manager.import_dictionary_file(picked);
                    if (imp.ok) {
                        refresh_dict_list(st);
                        refresh_phrase_list(st);
                        st->mark_dirty();
                        std::wstring status_msg = L"导入成功：";
                        if (!imp.entries.empty()) {
                            status_msg += std::to_wstring(imp.entries.size()) + L" 条词条";
                        }
                        if (!imp.phrases.empty()) {
                            if (!imp.entries.empty()) status_msg += L" + ";
                            status_msg += std::to_wstring(imp.phrases.size()) + L" 条短语";
                        }
                        status_msg += L"，请点击「保存并立即应用」使其生效。";
                        st->set_status(status_msg, StatusKind::Ok);
                    } else {
                        st->set_status(utf8_to_wide(imp.error_zh), StatusKind::Error);
                    }
                }
                return 0;
            }
            if (id == kIdBtnDictToggle && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendDlgItemMessageW(hwnd, kIdLstDicts, LB_GETCURSEL, 0, 0));
                const auto& dicts = st->manager.settings().imported_dicts;
                if (sel >= 0 && sel < static_cast<int>(dicts.size())) {
                    const auto rec = dicts[static_cast<std::size_t>(sel)];
                    st->manager.toggle_imported_dict(rec.id, !rec.enabled);
                    refresh_dict_list(st);
                    st->mark_dirty();
                }
                return 0;
            }
            if (id == kIdBtnDictRemove && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendDlgItemMessageW(hwnd, kIdLstDicts, LB_GETCURSEL, 0, 0));
                const auto& dicts = st->manager.settings().imported_dicts;
                if (sel >= 0 && sel < static_cast<int>(dicts.size())) {
                    const std::string did = dicts[static_cast<std::size_t>(sel)].id;
                    st->manager.remove_imported_dict(did);
                    refresh_dict_list(st);
                    st->mark_dirty();
                }
                return 0;
            }
            if (id == kIdBtnDictExport && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendDlgItemMessageW(hwnd, kIdLstDicts, LB_GETCURSEL, 0, 0));
                const auto& dicts = st->manager.settings().imported_dicts;
                if (sel >= 0 && sel < static_cast<int>(dicts.size())) {
                    const std::string did = dicts[static_cast<std::size_t>(sel)].id;
                    fs::path dest;
                    const std::wstring def_name = utf8_to_wide(did + ".dict.yaml");
                    const wchar_t filter[] = L"Rime 词库 (*.dict.yaml)\0*.dict.yaml\0所有文件 (*.*)\0*.*\0";
                    if (pick_save_file(hwnd, filter, def_name.c_str(), L"yaml", dest)) {
                        if (st->manager.export_imported_dict(did, dest)) {
                            st->set_status(L"已导出词库备份文件。", StatusKind::Ok);
                        } else {
                            st->set_status(L"导出词库备份失败。", StatusKind::Error);
                        }
                    }
                }
                return 0;
            }

            // Custom phrase actions
            if (id == kIdBtnPhraseAdd && code == BN_CLICKED) {
                const std::string pcode = wide_to_utf8(get_ctrl_text_w(GetDlgItem(hwnd, kIdEdtPhraseCode), 32));
                const std::string ptext = wide_to_utf8(get_ctrl_text_w(GetDlgItem(hwnd, kIdEdtPhraseText), 128));
                const std::string pw_str = wide_to_utf8(get_ctrl_text_w(GetDlgItem(hwnd, kIdEdtPhraseWeight), 8));
                std::uint32_t pw = 100U;
                dict_detail::parse_weight_clamped(pw_str, pw);
                if (st->manager.upsert_custom_phrase(pcode, ptext, pw)) {
                    refresh_phrase_list(st);
                    SetDlgItemTextW(hwnd, kIdEdtPhraseCode, L"");
                    SetDlgItemTextW(hwnd, kIdEdtPhraseText, L"");
                    st->mark_dirty();
                } else {
                    st->set_status(L"短语无效：编码需为 1-32 位小写字母/数字/下划线，短语内容不可为空。", StatusKind::Error);
                }
                return 0;
            }
            if (id == kIdBtnPhraseDel && code == BN_CLICKED) {
                const int sel = static_cast<int>(SendDlgItemMessageW(hwnd, kIdLstPhrases, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && st->manager.remove_custom_phrase(static_cast<std::size_t>(sel))) {
                    refresh_phrase_list(st);
                    st->mark_dirty();
                }
                return 0;
            }
            if (id == kIdBtnPhraseImport && code == BN_CLICKED) {
                fs::path picked;
                const wchar_t filter[] = L"短语文本 (*.txt;*.tsv)\0*.txt;*.tsv\0所有文件 (*.*)\0*.*\0";
                if (pick_open_file(hwnd, filter, picked)) {
                    const auto imp = st->manager.import_phrases_file(picked);
                    if (imp.ok) {
                        refresh_phrase_list(st);
                        st->mark_dirty();
                        st->set_status(L"成功导入 " + std::to_wstring(imp.phrases.size()) +
                                       L" 条自定义短语，请点击「保存并立即应用」。", StatusKind::Ok);
                    } else {
                        st->set_status(utf8_to_wide(imp.error_zh), StatusKind::Error);
                    }
                }
                return 0;
            }
            if (id == kIdBtnPhraseExport && code == BN_CLICKED) {
                fs::path dest;
                const wchar_t filter[] = L"Rime 短语文本 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
                if (pick_save_file(hwnd, filter, L"hagemi_custom_phrases.txt", L"txt", dest)) {
                    if (st->manager.export_custom_phrases(dest)) {
                        st->set_status(L"已导出自定义短语备份。", StatusKind::Ok);
                    } else {
                        st->set_status(L"导出自定义短语失败。", StatusKind::Error);
                    }
                }
                return 0;
            }

            // Maintenance actions
            if (id == kIdBtnDeployNow && code == BN_CLICKED) {
                trigger_deploy_now(st, false);
                return 0;
            }
            if (id == kIdBtnOpenRimeDir && code == BN_CLICKED) {
                ShellExecuteW(hwnd, L"open", st->manager.rime_dir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return 0;
            }
            if (id == kIdBtnOpenWeaselDict && code == BN_CLICKED) {
                const fs::path dep = find_companion_exe(L"WeaselDeployer.exe");
                if (!dep.empty()) {
                    ShellExecuteW(hwnd, L"open", dep.c_str(), L"/dict", dep.parent_path().c_str(), SW_SHOWNORMAL);
                } else {
                    st->set_status(L"未找到已安装的 WeaselDeployer.exe。", StatusKind::Warn);
                }
                return 0;
            }

            // Setting checkbox / combobox change notifications
            if (code == BN_CLICKED || code == CBN_SELCHANGE) {
                if ((id >= 1101 && id <= 1109) ||
                    (id >= 1201 && id <= 1214) ||
                    (id >= 1401 && id <= 1409) ||
                    (id >= 1501 && id <= 1504)) {
                    sync_settings_from_ui(st);
                    return 0;
                }
            }
            break;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show_cmd) try {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    struct ComGuard { ~ComGuard() { CoUninitialize(); } } com_guard;

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    LaunchOptions opts = parse_launch_options();
    if (!opts.explicit_dir) {
        if (is_elevated_or_system()) {
            MessageBoxW(nullptr,
                        L"请以普通用户身份打开 Hagemi IME 设置，不要以管理员身份运行。",
                        L"Hagemi IME 设置", MB_OK | MB_ICONWARNING);
            return 3;
        }
        opts.rime_dir = resolve_default_rime_dir();
    }
    if (opts.rime_dir.empty()) {
        MessageBoxW(nullptr, L"无法定位 Hagemi IME 用户配置目录。", L"Hagemi IME 设置", MB_OK | MB_ICONERROR);
        return 2;
    }

    auto state = std::make_unique<AppState>(std::move(opts));
    if (!state->manager.has_valid_dir()) {
        MessageBoxW(nullptr, L"指定的配置目录不存在或不满足安全路径要求。", L"Hagemi IME 设置", MB_OK | MB_ICONERROR);
        return 2;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hi;
    wc.lpszClassName = L"HagemiImeSettingsCenterWnd";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    if (RegisterClassExW(&wc) == 0) return 1;

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Hagemi IME 设置中心",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 960, 660,
        nullptr, nullptr, hi, state.get());
    if (!hwnd) return 1;

    ShowWindow(hwnd, show_cmd);
    UpdateWindow(hwnd);

    MSG msg{};
    for (;;) {
        const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
        if (ret == -1) return 1;
        if (ret == 0) break;
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
} catch (...) {
    return 1;
}
