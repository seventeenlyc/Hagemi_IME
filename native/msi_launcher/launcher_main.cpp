// Lightweight non-elevated user-session launcher for Windows Installer (MSI)
// installations of Hagemi IME.
//
// Designed to replace the legacy active/ + runtime-ready.v1 + PowerShell
// first-run chain with a fast, silent (WIN32 subsystem, no console flash),
// self-contained ordinary-user entry point.
//
// Modes:
//   (no args) / --first-run [--quiet] : idempotent first-run / start service
//   --deploy [--quiet]                : redeploy user Rime data & ensure ready
//   --quit [--quiet]                  : gracefully quit current user's server
//   --status                          : read-only JSON status to stdout
//
// Security boundaries:
// - Never runs WeaselServer.exe or WeaselDeployer.exe elevated or as SYSTEM.
// - Never deletes or overwrites user dictionaries or existing *.custom.yaml.
// - Never touches upstream Weasel binaries, registry keys, or other layouts.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <sddl.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "HagemiProductIdentity.hpp"
#include "HagemiRegistrationBackend.hpp"
#include "HagemiRegistrationObserver.hpp"
#include "first_run/ordinary_runtime.hpp"
#include "msi_common/msi_identity.hpp"

namespace {

namespace fs = std::filesystem;
namespace reg_native = hagemi::installer_registration_native;
namespace gate = hagemi::runtime_gate;
using first_run::Handle;
using first_run::UserTree;

enum class Mode { first_run, deploy, quit, status };

struct Options {
  Mode mode = Mode::first_run;
  bool quiet = false;
  bool strict_tip = false;
};

struct SessionMutex {
  Handle handle;
  bool acquired = false;
  explicit SessionMutex(Handle&& h) : handle(std::move(h)) {}
  ~SessionMutex() {
    if (acquired) ReleaseMutex(handle.value);
  }
  SessionMutex(SessionMutex&& other) noexcept
      : handle(std::move(other.handle)), acquired(other.acquired) {
    other.acquired = false;
  }
  SessionMutex(const SessionMutex&) = delete;
  SessionMutex& operator=(const SessionMutex&) = delete;
};

std::optional<Options> parse_args() {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return std::nullopt;
  struct FreeArgv {
    wchar_t** p;
    ~FreeArgv() { LocalFree(p); }
  } guard{argv};

  Options opts;
  bool mode_set = false;
  for (int i = 1; i < argc; ++i) {
    const std::wstring_view arg(argv[i]);
    if (arg == L"--first-run") {
      if (mode_set) return std::nullopt;
      opts.mode = Mode::first_run;
      mode_set = true;
    } else if (arg == L"--deploy") {
      if (mode_set) return std::nullopt;
      opts.mode = Mode::deploy;
      mode_set = true;
    } else if (arg == L"--quit") {
      if (mode_set) return std::nullopt;
      opts.mode = Mode::quit;
      mode_set = true;
    } else if (arg == L"--status") {
      if (mode_set) return std::nullopt;
      opts.mode = Mode::status;
      mode_set = true;
    } else if (arg == L"--quiet") {
      opts.quiet = true;
    } else if (arg == L"--strict-tip") {
      opts.strict_tip = true;
    } else {
      return std::nullopt;
    }
  }
  return opts;
}

bool is_ordinary_medium_token() noexcept {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
  Handle token(raw);

  TOKEN_ELEVATION elev{};
  DWORD n = 0;
  if (!GetTokenInformation(token.value, TokenElevation, &elev, sizeof(elev), &n) ||
      n != sizeof(elev) || elev.TokenIsElevated) {
    return false;
  }

  alignas(void*) std::array<BYTE, 256> il_buf{};
  if (!GetTokenInformation(token.value, TokenIntegrityLevel, il_buf.data(),
                           static_cast<DWORD>(il_buf.size()), &n)) {
    return false;
  }
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(il_buf.data());
  if (!IsValidSid(label->Label.Sid)) return false;
  const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
  return count > 0 &&
         *GetSidSubAuthority(label->Label.Sid, count - 1) == SECURITY_MANDATORY_MEDIUM_RID;
}

std::optional<std::wstring> current_user_sid_string() {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return std::nullopt;
  Handle token(raw);
  alignas(void*) std::array<BYTE, 256> buf{};
  DWORD n = 0;
  if (!GetTokenInformation(token.value, TokenUser, buf.data(),
                           static_cast<DWORD>(buf.size()), &n)) {
    return std::nullopt;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
  if (!IsValidSid(user->User.Sid)) return std::nullopt;
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(user->User.Sid, &sid) || !sid) return std::nullopt;
  std::wstring out(sid);
  LocalFree(sid);
  return out;
}

std::optional<SessionMutex> acquire_launcher_mutex(bool global_scope) {
  const auto sid = current_user_sid_string();
  if (!sid) return std::nullopt;
  const std::wstring name =
      std::wstring(global_scope ? L"Global\\HagemiIME-MsiLauncher-Profile-"
                                : L"Local\\HagemiIME-MsiLauncher-") +
      *sid;
  HANDLE raw = CreateMutexW(nullptr, FALSE, name.c_str());
  Handle mutex(raw ? raw : INVALID_HANDLE_VALUE);
  if (!mutex.valid()) return std::nullopt;
  SessionMutex lock(std::move(mutex));
  const DWORD wait = WaitForSingleObject(lock.handle.value, 15000);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return std::nullopt;
  lock.acquired = true;
  return std::optional<SessionMutex>(std::move(lock));
}

std::optional<fs::path> resolve_own_install_root() {
  wchar_t module_path[32768]{};
  const DWORD n = GetModuleFileNameW(nullptr, module_path, 32768);
  if (!n || n >= 32768) return std::nullopt;
  const auto root = hagemi::msi::install_root_from_launcher_path(std::wstring_view(module_path, n));
  if (!root) return std::nullopt;
  const fs::path p(*root);
  if (!reg_native::safe_path(p, false)) return std::nullopt;
  for (const auto& rel : {
           fs::path(L"x64") / hagemi::msi::kX64DllNameW,
           fs::path(L"x86") / hagemi::msi::kX86DllNameW,
           fs::path(L"x64") / L"WeaselServer.exe",
           fs::path(L"x64") / L"WeaselDeployer.exe",
       }) {
    if (!reg_native::safe_path(p / rel, true)) return std::nullopt;
  }
  return p;
}

std::wstring strip_0x_prefix(std::wstring_view id) {
  if (id.size() >= 2 && id[0] == L'0' && (id[1] == L'x' || id[1] == L'X')) {
    return std::wstring(id.substr(2));
  }
  return std::wstring(id);
}

enum class TipEnableStatus { already_present, appended, unavailable };

// Pure C++ targeted TIP enablement via input.dll (zero PowerShell dependency).
// Only appends Hagemi's own fixed Simplified Chinese TIP with flags=0; never
// replaces the user's language list or changes their default input method.
TipEnableStatus ensure_user_tip_enabled(bool mutate) {
  HMODULE mod = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!mod) return TipEnableStatus::unavailable;
  struct FreeMod {
    HMODULE m;
    ~FreeMod() { FreeLibrary(m); }
  } guard{mod};

  // Matches WinSDK input.h LAYOUTORTIPPROFILE layout for EnumEnabledLayoutOrTip.
  struct LayoutOrTipProfile {
    DWORD dwProfileType;
    LANGID langid;
    CLSID clsid;
    GUID guidProfile;
    GUID catid;
    DWORD dwSubstituteLayout;
    DWORD dwFlags;
    WCHAR szId[MAX_PATH];
  };
  using EnumEnabledFn = UINT(WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, LayoutOrTipProfile*, UINT);
  using InstallTipFn = BOOL(WINAPI*)(LPCWSTR, DWORD);

  const auto enum_fn =
      reinterpret_cast<EnumEnabledFn>(GetProcAddress(mod, "EnumEnabledLayoutOrTip"));
  const auto install_fn =
      reinterpret_cast<InstallTipFn>(GetProcAddress(mod, "InstallLayoutOrTip"));

  const std::wstring target_norm = strip_0x_prefix(hagemi::msi::kProductTipTokenW);

  auto is_present = [&]() -> bool {
    if (!enum_fn) return false;
    const UINT count = enum_fn(nullptr, nullptr, nullptr, nullptr, 0);
    if (count == 0 || count > 256) return false;
    std::vector<LayoutOrTipProfile> items(count);
    const UINT filled = enum_fn(nullptr, nullptr, nullptr, items.data(), count);
    for (UINT i = 0; i < filled; ++i) {
      if (items[i].langid == 0x0804 &&
          IsEqualGUID(items[i].clsid, hagemi::identity::kTextService) &&
          IsEqualGUID(items[i].guidProfile, hagemi::identity::kProfile)) {
        return true;
      }
      items[i].szId[MAX_PATH - 1] = L'\0';
      if (hagemi::msi::iequals_ascii(strip_0x_prefix(items[i].szId), target_norm)) {
        return true;
      }
    }
    return false;
  };

  if (is_present()) return TipEnableStatus::already_present;
  if (!mutate || !install_fn) return TipEnableStatus::unavailable;

  if (!install_fn(hagemi::msi::kProductTipTokenW, 0)) {
    return TipEnableStatus::unavailable;
  }
  for (int i = 0; i < 12; ++i) {
    if (is_present()) return TipEnableStatus::appended;
    Sleep(150);
  }
  // InstallLayoutOrTip returned TRUE; report appended even if language enumeration lags.
  return TipEnableStatus::appended;
}

void write_console_line(const std::string& text) {
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!out || out == INVALID_HANDLE_VALUE) {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
      out = GetStdHandle(STD_OUTPUT_HANDLE);
    }
  }
  if (out && out != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  }
}

void notify_user(const Options& opts, const wchar_t* text, UINT flags) {
  if (!opts.quiet) {
    MessageBoxW(nullptr, text, L"Hagemi IME", flags);
  }
}

std::string compute_shared_config_tag(const fs::path& root) {
  const fs::path shared_data = root / L"x64" / L"data";
  std::uint64_t h = 14695981039346656037ULL;
  auto feed_file = [&](const fs::path& p) {
    Handle f(CreateFileW(p.c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!f.valid() || !first_run::canonical_handle(f.value, p, false)) {
      h ^= 0xFFu;
      h *= 1099511628211ULL;
      return;
    }
    std::array<unsigned char, 4096> buf{};
    DWORD n = 0;
    while (ReadFile(f.value, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) && n > 0) {
      for (DWORD i = 0; i < n; ++i) {
        h ^= buf[i];
        h *= 1099511628211ULL;
      }
    }
    h ^= 0x5Au;
    h *= 1099511628211ULL;
  };
  feed_file(shared_data / L"default.yaml");
  feed_file(shared_data / L"weasel.yaml");
  feed_file(shared_data / L"hagemi_pinyin_simp.schema.yaml");
  feed_file(shared_data / L"hagemi_fuzzy_pinyin.yaml");
  feed_file(shared_data / L"hagemi_english.schema.yaml");
  char hex[20]{};
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
  return std::string(hex);
}

bool launcher_state_matches_tag(const std::string& tag) {
  PWSTR raw = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) || !raw) {
    return false;
  }
  const fs::path state_path = fs::path(raw) / L"HagemiIME" / L"launcher_state.json";
  CoTaskMemFree(raw);
  Handle f(CreateFileW(state_path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!f.valid() || !first_run::canonical_handle(f.value, state_path, false)) return false;
  std::string content(4096, '\0');
  DWORD n = 0;
  if (!ReadFile(f.value, content.data(), static_cast<DWORD>(content.size()), &n, nullptr) || n == 0) {
    return false;
  }
  content.resize(n);
  const std::string needle = "\"config_tag\":\"" + tag + "\"";
  return content.find(needle) != std::string::npos;
}

bool write_advisory_state(const fs::path& root, const char* status_text,
                          const std::string& config_tag) {
  PWSTR raw = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) || !raw) {
    return false;
  }
  fs::path parent(raw);
  CoTaskMemFree(raw);
  if (!first_run::safe_absolute(parent)) return false;

  UserTree t{parent, parent / L"HagemiIME", {}};
  auto current = parent.root_path();
  for (const auto& part : parent.relative_path()) {
    current /= part;
    if (!first_run::hold_dir(t, current)) return false;
  }
  if (!first_run::make_dir(t, t.rime)) return false;

  const fs::path final_path = t.rime / L"launcher_state.json";
  if (!first_run::missing(final_path) && !first_run::regular_file(final_path)) return false;

  GUID id{};
  if (FAILED(CoCreateGuid(&id))) return false;
  wchar_t guid[40]{};
  if (!StringFromGUID2(id, guid, 40)) return false;
  const fs::path temp = t.rime / (std::wstring(L".launcher-") + guid + L".tmp");

  SYSTEMTIME now{};
  GetSystemTime(&now);
  char when[40]{};
  if (std::snprintf(when, sizeof(when), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                    unsigned(now.wYear), unsigned(now.wMonth), unsigned(now.wDay),
                    unsigned(now.wHour), unsigned(now.wMinute), unsigned(now.wSecond)) <= 0) {
    return false;
  }

  std::string root_utf8;
  const std::wstring root_w = root.wstring();
  const int needed = WideCharToMultiByte(CP_UTF8, 0, root_w.data(), static_cast<int>(root_w.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (needed > 0) {
    root_utf8.resize(static_cast<std::size_t>(needed));
    WideCharToMultiByte(CP_UTF8, 0, root_w.data(), static_cast<int>(root_w.size()),
                        root_utf8.data(), needed, nullptr, nullptr);
  }
  std::string escaped_root;
  for (char c : root_utf8) {
    if (c == '\\' || c == '"') escaped_root.push_back('\\');
    escaped_root.push_back(c);
  }

  const std::string body = "{\"schema_version\":1,\"installer\":\"msi\",\"install_root\":\"" +
                           escaped_root + "\",\"config_tag\":\"" + config_tag +
                           "\",\"updated_at_utc\":\"" + when +
                           "\",\"status\":\"" + status_text + "\"}\n";
  bool owned = false;
  bool flushed = false;
  {
    Handle f(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f.valid()) return false;
    owned = true;
    DWORD written = 0;
    flushed = WriteFile(f.value, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) &&
              written == body.size() && FlushFileBuffers(f.value);
  }
  if (flushed && MoveFileExW(temp.c_str(), final_path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return true;
  }
  if (owned) DeleteFileW(temp.c_str());
  return false;
}

int run_status(const fs::path& root) {
  const bool ordinary = is_ordinary_medium_token();
  reg_native::WindowsRegistrationObserver reg_obs(root);
  const bool registered =
      reg_obs.inspect_first_run() != reg_native::WindowsRegistrationObserver::FirstRunRegistration::unknown;
  const auto tip = ensure_user_tip_enabled(false);
  const auto pipe = first_run::pipe_name();
  const fs::path server = root / L"x64" / L"WeaselServer.exe";
  const bool server_ready =
      ordinary && pipe &&
      first_run::pipe_state(*pipe, 0, server) == first_run::Pipe::owned &&
      first_run::actual_service_ready(*pipe, 0, server);

  const std::string json =
      std::string("{\"ordinary_medium\":") + (ordinary ? "true" : "false") +
      ",\"registered\":" + (registered ? "true" : "false") +
      ",\"tip_enabled\":" + (tip == TipEnableStatus::already_present ? "true" : "false") +
      ",\"server_ready\":" + (server_ready ? "true" : "false") + "}\n";
  write_console_line(json);
  return (registered && server_ready) ? 0 : 10;
}

int run_quit(const fs::path& root) {
  const auto pipe = first_run::pipe_name();
  if (!pipe) return 62;
  const fs::path server = root / L"x64" / L"WeaselServer.exe";
  const auto state = first_run::pipe_state(*pipe, 0, server);
  if (state == first_run::Pipe::absent) return 0;
  if (state != first_run::Pipe::owned) return 63;

  (void)first_run::run(server, L"/q", root / L"x64", 15000);
  const ULONGLONG deadline = GetTickCount64() + 10000;
  while (GetTickCount64() < deadline) {
    if (first_run::pipe_state(*pipe, 0, server) == first_run::Pipe::absent) return 0;
    Sleep(150);
  }
  return 68;
}

bool uses_simplified_base(const fs::path& root) {
  return first_run::regular_file(root / L"x64" / L"data" / L"hagemi_pinyin_simp.schema.yaml");
}

bool uses_curated_pack(const fs::path& root) {
  return first_run::regular_file(root / L"x64" / L"data" / L"hagemi_modern_curated.dict.yaml");
}

bool uses_english_dict(const fs::path& root) {
  return first_run::regular_file(root / L"x64" / L"data" / L"hagemi_english.dict.yaml");
}

bool msi_configs_present(const fs::path& root, const UserTree& t) {
  if (!uses_simplified_base(root)) {
    return first_run::configs_present(t);
  }
  return first_run::regular_file(t.rime / L"default.custom.yaml");
}

bool msi_build_present(const fs::path& root, UserTree& t) {
  if (!uses_simplified_base(root)) {
    return first_run::build_present(t);
  }
  const auto build = t.rime / L"build";
  UserTree check{t.roaming, t.rime, {}};
  if (!first_run::hold_dir(check, build) ||
      !first_run::nonempty_compiled(build / L"default.yaml") ||
      !first_run::nonempty_compiled(build / L"weasel.yaml") ||
      !first_run::nonempty_compiled(build / L"hagemi_pinyin_simp.schema.yaml") ||
      !first_run::nonempty_compiled(build / L"hagemi_pinyin_simp.table.bin") ||
      !first_run::nonempty_compiled(build / L"hagemi_pinyin_simp.prism.bin")) {
    return false;
  }
  if (uses_curated_pack(root) &&
      !first_run::nonempty_compiled(build / L"hagemi_modern_curated.table.bin")) {
    return false;
  }
  if (uses_english_dict(root) &&
      (!first_run::nonempty_compiled(build / L"hagemi_english.table.bin") ||
       !first_run::nonempty_compiled(build / L"hagemi_english.prism.bin"))) {
    return false;
  }
  return true;
}

bool msi_seed_defaults_locked(const fs::path& root, UserTree& t, const gate::Gate& owner) {
  if (!uses_simplified_base(root)) {
    return first_run::seed_defaults_locked(t, owner);
  }
  if (!owner.owns_maintenance_for(t.rime) || !first_run::profile_tree_safe(t.rime)) {
    return false;
  }
  constexpr std::string_view ascii =
      "patch:\n"
      "  ascii_composer/switch_key/Shift_L: commit_code\n"
      "  ascii_composer/switch_key/Shift_R: commit_code\n";
  return first_run::seed_missing_file(t.rime, L"default.custom.yaml", ascii) &&
         msi_configs_present(root, t);
}

bool msi_deploy_after_seed(const fs::path& root, UserTree& t, const std::wstring& pipe) {
  return msi_configs_present(root, t) && first_run::deploy_preflight(root, t, pipe) &&
         first_run::run(root / L"x64" / L"WeaselDeployer.exe", L"/deploy", root / L"x64", 120000) &&
         msi_build_present(root, t);
}

bool deploy_with_or_without_server(const fs::path& root, UserTree& t, const std::wstring& pipe,
                                   bool force_deploy) {
  const fs::path server = root / L"x64" / L"WeaselServer.exe";
  const fs::path deployer = root / L"x64" / L"WeaselDeployer.exe";
  const auto initial = first_run::pipe_state(pipe, 0, server);

  if (initial == first_run::Pipe::foreign || initial == first_run::Pipe::busy) {
    return false;
  }

  if (initial == first_run::Pipe::absent) {
    // Acquire maintenance gate to safely seed any missing defaults without
    // overwriting existing user configuration or user dictionaries.
    auto g = gate::Gate::open_current_user();
    if (!g) return false;
    if (g->try_acquire(gate::Role::maintenance) != gate::Result::acquired) return false;
    if (!first_run::deploy_preflight(root, t, pipe) || !msi_seed_defaults_locked(root, t, *g)) {
      return false;
    }
    if (!g->release()) return false;
    g.reset();

    if (force_deploy || !msi_build_present(root, t)) {
      return msi_deploy_after_seed(root, t, pipe);
    }
    return true;
  }

  // Server is already running for this user/session.
  if (force_deploy || !msi_build_present(root, t)) {
    // WeaselDeployer coordinates maintenance directly with the live server
    // via weasel-shared-runtime-gate.patch without killing the process.
    return first_run::run(deployer, L"/deploy", root / L"x64", 120000) &&
           msi_build_present(root, t);
  }
  return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  const auto opts = parse_args();
  if (!opts) return 2;

  const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com_hr)) return 53;
  struct ComGuard {
    ~ComGuard() { CoUninitialize(); }
  } com_guard;

  const auto root = resolve_own_install_root();
  if (!root) {
    notify_user(*opts, L"未找到有效的 Hagemi IME 安装目录，请重新安装。", MB_OK | MB_ICONERROR);
    return 51;
  }

  if (opts->mode == Mode::status) {
    return run_status(*root);
  }

  if (!is_ordinary_medium_token()) {
    notify_user(*opts,
                L"请以普通用户权限启动 Hagemi IME，不要以管理员身份运行输入法服务。",
                MB_OK | MB_ICONWARNING);
    return 3;
  }

  if (opts->mode == Mode::quit) {
    return run_quit(*root);
  }

  reg_native::WindowsRegistrationObserver reg_obs(*root);
  if (reg_obs.inspect_first_run() ==
      reg_native::WindowsRegistrationObserver::FirstRunRegistration::unknown) {
    notify_user(*opts, L"Hagemi IME 系统输入法注册不完整，请通过 Windows 安装程序修复。",
                MB_OK | MB_ICONERROR);
    return 54;
  }

  auto profile_lock = acquire_launcher_mutex(true);
  auto session_lock = acquire_launcher_mutex(false);
  if (!profile_lock || !session_lock) return 55;

  const auto pipe = first_run::pipe_name();
  if (!pipe) return 62;

  auto tree = first_run::user_tree(true);
  if (!tree) return 61;

  const std::string config_tag = compute_shared_config_tag(*root);
  const bool config_changed = !launcher_state_matches_tag(config_tag);
  const bool force_deploy = (opts->mode == Mode::deploy) || config_changed;
  if (!deploy_with_or_without_server(*root, *tree, *pipe, force_deploy)) {
    notify_user(*opts, L"Hagemi IME 词库部署未完成，请稍后重试。", MB_OK | MB_ICONWARNING);
    return 64;
  }

  const auto tip_status = ensure_user_tip_enabled(true);
  if (opts->strict_tip && tip_status == TipEnableStatus::unavailable) {
    return 66;
  }

  const fs::path server = *root / L"x64" / L"WeaselServer.exe";
  const auto state = first_run::pipe_state(*pipe, 0, server);
  std::optional<first_run::OwnedServer> started;
  if (state == first_run::Pipe::absent) {
    started = first_run::launch_server(*root, *pipe);
    if (!started) {
      notify_user(*opts, L"无法启动 Hagemi IME 输入服务，请稍后重试。", MB_OK | MB_ICONERROR);
      return 67;
    }
  } else if (state != first_run::Pipe::owned) {
    return 68;
  }

  if (!msi_build_present(*root, *tree) ||
      !first_run::actual_service_ready(*pipe, started ? started->pid : 0, server)) {
    return 69;
  }

  if (started && !first_run::release_running(*started)) {
    return 70;
  }

  (void)write_advisory_state(*root, force_deploy ? "deployed_ready" : "ready", config_tag);
  return 0;
}
