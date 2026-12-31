// Native Windows Installer (MSI) Custom Action DLL for Hagemi IME.
//
// Responsibilities:
// 1. HagemiStopProductRuntime: gracefully stop only this product's own runtime
//    processes under INSTALLFOLDER (never upstream Weasel or external hosts).
// 2. HagemiRegisterTsf / HagemiRollbackRegisterTsf: register x64 & x86 TSF/COM
//    DLLs using system regsvr32 with TEXTSERVICE_PROFILE=hans and verify HKLM
//    64/32-bit COM + 5-locale TIP + ITfInputProcessorProfileMgr readback.
// 3. HagemiUnregisterTsf / HagemiRollbackUnregisterTsf: unregister x86 & x64
//    TSF/COM DLLs on full uninstall (never during MajorUpgrade), with strictly
//    scoped fallback cleanup of ONLY Hagemi's own CLSID/TIP subtrees.
//
// User profiles (%APPDATA%\HagemiIME\Rime) are never modified or deleted here.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <msi.h>
#include <msiquery.h>
#include <msctf.h>
#include <objbase.h>
#include <tlhelp32.h>

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "HagemiProductIdentity.hpp"
#include "HagemiRegistrationBackend.hpp"
#include "HagemiRegistrationObserver.hpp"
#include "msi_common/msi_identity.hpp"

namespace {

namespace fs = std::filesystem;
namespace reg_native = hagemi::installer_registration_native;
namespace reg = hagemi::installer;

struct ScopedHandle {
  HANDLE h = nullptr;
  explicit ScopedHandle(HANDLE v = nullptr) noexcept : h(v) {}
  ~ScopedHandle() {
    if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
  ScopedHandle(const ScopedHandle&) = delete;
  ScopedHandle& operator=(const ScopedHandle&) = delete;
  [[nodiscard]] bool valid() const noexcept { return h && h != INVALID_HANDLE_VALUE; }
};

struct ScopedCom {
  HRESULT hr = E_FAIL;
  ScopedCom() noexcept : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
  ~ScopedCom() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
  [[nodiscard]] bool ok() const noexcept {
    return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
  }
};

struct BoundedRegistrationLock {
  HANDLE h = nullptr;
  bool acquired = false;
  explicit BoundedRegistrationLock(DWORD timeout_ms = 15000) noexcept {
    h = CreateMutexW(nullptr, FALSE,
                     L"Global\\HagemiIME-Registration-EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6");
    if (!h) return;
    const DWORD rc = WaitForSingleObject(h, timeout_ms);
    if (rc == WAIT_OBJECT_0 || rc == WAIT_ABANDONED) {
      acquired = true;
    }
  }
  ~BoundedRegistrationLock() {
    if (h) {
      if (acquired) ReleaseMutex(h);
      CloseHandle(h);
    }
  }
  BoundedRegistrationLock(const BoundedRegistrationLock&) = delete;
  BoundedRegistrationLock& operator=(const BoundedRegistrationLock&) = delete;
};

void log_msi(MSIHANDLE hInstall, const std::wstring& message) noexcept {
  try {
    PMSIHANDLE rec = MsiCreateRecord(1);
    if (!rec) return;
    const std::wstring line = L"[HagemiMSI] " + message;
    if (MsiRecordSetStringW(rec, 0, line.c_str()) == ERROR_SUCCESS) {
      MsiProcessMessage(hInstall, INSTALLMESSAGE_INFO, rec);
    }
  } catch (...) {
  }
}

std::optional<std::wstring> read_msi_property(MSIHANDLE hInstall, const wchar_t* name) {
  DWORD len = 0;
  UINT rc = MsiGetPropertyW(hInstall, name, const_cast<LPWSTR>(L""), &len);
  if (rc == ERROR_SUCCESS) return std::wstring{};
  if (rc != ERROR_MORE_DATA || len > 32768) return std::nullopt;
  std::wstring buf(len + 1, L'\0');
  DWORD cap = len + 1;
  rc = MsiGetPropertyW(hInstall, name, buf.data(), &cap);
  if (rc != ERROR_SUCCESS) return std::nullopt;
  buf.resize(cap);
  return buf;
}

std::optional<std::wstring> resolve_install_root(MSIHANDLE hInstall, bool deferred) {
  if (deferred) {
    const auto data = read_msi_property(hInstall, L"CustomActionData");
    if (!data) return std::nullopt;
    return hagemi::msi::parse_install_root_from_data(*data);
  }
  const auto prop = read_msi_property(hInstall, L"INSTALLFOLDER");
  if (!prop) return std::nullopt;
  return hagemi::msi::normalize_install_root(*prop);
}

std::optional<std::wstring> canonical_dos_path(const fs::path& p) {
  ScopedHandle file(CreateFileW(
      p.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!file.valid()) return std::nullopt;
  BY_HANDLE_FILE_INFORMATION info{};
  if (GetFileType(file.h) != FILE_TYPE_DISK ||
      !GetFileInformationByHandle(file.h, &info) ||
      (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
    return std::nullopt;
  }
  wchar_t out[32768]{};
  const DWORD n = GetFinalPathNameByHandleW(
      file.h, out, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (!n || n >= 32768) return std::nullopt;
  return std::wstring(out, n);
}

bool is_local_system_current_process() noexcept {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
  ScopedHandle token(raw);
  alignas(void*) std::array<BYTE, 256> buf{};
  DWORD n = 0;
  if (!GetTokenInformation(token.h, TokenUser, buf.data(),
                           static_cast<DWORD>(buf.size()), &n)) {
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
  return IsValidSid(user->User.Sid) && IsWellKnownSid(user->User.Sid, WinLocalSystemSid);
}

bool is_medium_non_elevated_current_process() noexcept {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
  ScopedHandle token(raw);
  TOKEN_ELEVATION elev{};
  DWORD n = 0;
  if (!GetTokenInformation(token.h, TokenElevation, &elev, sizeof(elev), &n) ||
      n != sizeof(elev) || elev.TokenIsElevated) {
    return false;
  }
  alignas(void*) std::array<BYTE, 256> buf{};
  if (!GetTokenInformation(token.h, TokenIntegrityLevel, buf.data(),
                           static_cast<DWORD>(buf.size()), &n)) {
    return false;
  }
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buf.data());
  if (!IsValidSid(label->Label.Sid)) return false;
  const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
  return count > 0 &&
         *GetSidSubAuthority(label->Label.Sid, count - 1) == SECURITY_MANDATORY_MEDIUM_RID;
}

struct WindowCloseCtx {
  DWORD target_pid = 0;
};

BOOL CALLBACK close_matching_windows(HWND hwnd, LPARAM lparam) {
  const auto* ctx = reinterpret_cast<const WindowCloseCtx*>(lparam);
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == ctx->target_pid) {
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
  }
  return TRUE;
}

std::vector<DWORD> find_own_runtime_pids(const fs::path& root) {
  const std::array<std::wstring, 6> allowed_targets = {
      L"\\\\?\\" + (root / L"x64" / L"WeaselServer.exe").wstring(),
      L"\\\\?\\" + (root / L"x86" / L"WeaselServer.exe").wstring(),
      L"\\\\?\\" + (root / L"x64" / L"WeaselDeployer.exe").wstring(),
      L"\\\\?\\" + (root / L"x86" / L"WeaselDeployer.exe").wstring(),
      L"\\\\?\\" + (root / L"x64" / L"hagemi_worker.exe").wstring(),
      L"\\\\?\\" + (root / L"x64" / L"HagemiIME-Launcher.exe").wstring(),
  };

  std::vector<DWORD> pids;
  ScopedHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snap.valid()) return pids;

  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (!Process32FirstW(snap.h, &entry)) return pids;

  const DWORD self_pid = GetCurrentProcessId();
  do {
    if (entry.th32ProcessID == 0 || entry.th32ProcessID == self_pid) continue;
    if (!reg_native::equal_path(entry.szExeFile, L"WeaselServer.exe") &&
        !reg_native::equal_path(entry.szExeFile, L"WeaselDeployer.exe") &&
        !reg_native::equal_path(entry.szExeFile, L"hagemi_worker.exe") &&
        !reg_native::equal_path(entry.szExeFile, L"HagemiIME-Launcher.exe")) {
      continue;
    }
    ScopedHandle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                  FALSE, entry.th32ProcessID));
    if (!proc.valid()) continue;
    if (WaitForSingleObject(proc.h, 0) == WAIT_OBJECT_0) continue;

    wchar_t image[32768]{};
    DWORD size = 32768;
    if (!QueryFullProcessImageNameW(proc.h, 0, image, &size) || !size) continue;
    const auto canonical = canonical_dos_path(fs::path(std::wstring(image, size)));
    if (!canonical) continue;

    for (const auto& target : allowed_targets) {
      if (reg_native::equal_path(*canonical, target)) {
        pids.push_back(entry.th32ProcessID);
        break;
      }
    }
  } while (Process32NextW(snap.h, &entry));
  return pids;
}

void run_graceful_server_quit(const fs::path& root) {
  const fs::path server = root / L"x64" / L"WeaselServer.exe";
  if (!reg_native::safe_path(server, true)) return;
  if (!is_medium_non_elevated_current_process()) return;
  std::wstring cmd = L"\"" + server.wstring() + L"\" /q";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(server.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                     CREATE_NO_WINDOW, nullptr, server.parent_path().c_str(),
                     &si, &pi)) {
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 4000);
    CloseHandle(pi.hProcess);
  }
}

void wait_for_pids(const std::vector<DWORD>& pids, DWORD timeout_ms) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  for (DWORD pid : pids) {
    ScopedHandle proc(OpenProcess(SYNCHRONIZE, FALSE, pid));
    if (!proc.valid()) continue;
    const ULONGLONG now = GetTickCount64();
    const DWORD remain = (now < deadline) ? static_cast<DWORD>(deadline - now) : 0;
    WaitForSingleObject(proc.h, remain);
  }
}

bool invoke_regsvr32(MSIHANDLE hInstall, const fs::path& dll_path, reg::Arch arch, bool unreg) {
  if (!reg_native::safe_path(dll_path, true) || !reg_native::correct_pe(dll_path, arch, true)) {
    log_msi(hInstall, L"Rejected unsafe or wrong-architecture DLL: " + dll_path.wstring());
    return false;
  }
  const fs::path program = reg_native::system_directory(arch == reg::Arch::x86) / L"regsvr32.exe";
  if (!reg_native::verified_system_program(program) ||
      !reg_native::correct_pe(program, arch, false)) {
    log_msi(hInstall, L"Rejected system regsvr32 verification: " + program.wstring());
    return false;
  }
  if (!SetEnvironmentVariableW(L"TEXTSERVICE_PROFILE", L"hans")) {
    log_msi(hInstall, L"Failed to set TEXTSERVICE_PROFILE=hans");
    return false;
  }
  std::wstring cmd = L"\"" + program.wstring() + L"\" /s " +
                     (unreg ? L"/u " : L"") + L"\"" + dll_path.wstring() + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(program.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, dll_path.parent_path().c_str(),
                      &si, &pi)) {
    log_msi(hInstall, L"CreateProcessW failed for regsvr32, error=" +
                          std::to_wstring(GetLastError()));
    return false;
  }
  CloseHandle(pi.hThread);
  const DWORD wait = WaitForSingleObject(pi.hProcess, 45000);
  DWORD code = 1;
  if (wait == WAIT_OBJECT_0) {
    if (!GetExitCodeProcess(pi.hProcess, &code)) code = 1;
  } else {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
  }
  CloseHandle(pi.hProcess);
  log_msi(hInstall, std::wstring(L"regsvr32 arch=") + (arch == reg::Arch::x64 ? L"x64" : L"x86") +
                        L" unreg=" + (unreg ? L"1" : L"0") + L" wait=" + std::to_wstring(wait) +
                        L" exit=" + std::to_wstring(code));
  return wait == WAIT_OBJECT_0 && code == 0;
}

std::wstring clsid_subkey() {
  return L"Software\\Classes\\CLSID\\" + reg_native::guid_text(hagemi::identity::kTextService);
}

std::wstring tip_subkey() {
  return L"Software\\Microsoft\\CTF\\TIP\\" + reg_native::guid_text(hagemi::identity::kTextService);
}

// Read existing HKLM CLSID InprocServer32 value for a given view.
// Returns std::nullopt if absent, empty string on unreadable/corrupted key,
// or the registered DLL path when present.
std::optional<std::wstring> query_hklm_inproc_path(reg::Arch arch, bool& malformed) {
  malformed = false;
  reg_native::Key clsid_key;
  const LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, clsid_subkey().c_str(), 0,
                                KEY_READ | reg_native::WindowsRegistrationObserver::view(arch),
                                &clsid_key.h);
  if (reg_native::missing(rc)) return std::nullopt;
  if (rc != ERROR_SUCCESS) {
    malformed = true;
    return std::wstring{};
  }
  reg_native::Key inproc;
  if (RegOpenKeyExW(clsid_key.h, L"InprocServer32", 0,
                    KEY_READ | reg_native::WindowsRegistrationObserver::view(arch),
                    &inproc.h) != ERROR_SUCCESS) {
    malformed = true;
    return std::wstring{};
  }
  bool ok = true;
  const std::wstring path = reg_native::value(inproc.h, nullptr, ok);
  if (!ok) {
    malformed = true;
    return std::wstring{};
  }
  return path;
}

bool verify_hklm_registered(MSIHANDLE hInstall, const fs::path& root) {
  const std::wstring cls = clsid_subkey();
  const std::wstring tip = tip_subkey();
  const std::wstring expected_x64 = (root / L"x64" / hagemi::msi::kX64DllNameW).wstring();
  const std::wstring expected_x86 = (root / L"x86" / hagemi::msi::kX86DllNameW).wstring();

  for (reg::Arch arch : {reg::Arch::x64, reg::Arch::x86}) {
    const REGSAM view = reg_native::WindowsRegistrationObserver::view(arch);
    reg_native::Key clsid_key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, cls.c_str(), 0, KEY_READ | view, &clsid_key.h) !=
        ERROR_SUCCESS) {
      log_msi(hInstall, L"Missing HKLM CLSID after register");
      return false;
    }
    reg_native::Key inproc;
    if (RegOpenKeyExW(clsid_key.h, L"InprocServer32", 0, KEY_READ | view, &inproc.h) !=
        ERROR_SUCCESS) {
      log_msi(hInstall, L"Missing InprocServer32 after register");
      return false;
    }
    bool ok = true;
    const std::wstring actual = reg_native::value(inproc.h, nullptr, ok);
    const std::wstring model = reg_native::value(inproc.h, L"ThreadingModel", ok);
    const std::wstring& expected = (arch == reg::Arch::x64) ? expected_x64 : expected_x86;
    if (!ok || !reg_native::equal_path(actual, expected) || model != L"Apartment") {
      log_msi(hInstall, L"InprocServer32 mismatch: got='" + actual + L"' expected='" + expected +
                            L"' model='" + model + L"'");
      return false;
    }

    // Verify HKLM 5-language TIP tree in both 64/32 views.
    reg_native::Key tip_key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, tip.c_str(), 0, KEY_READ | view, &tip_key.h) !=
        ERROR_SUCCESS) {
      log_msi(hInstall, L"Missing HKLM TIP key after register");
      return false;
    }
    reg_native::Key langs;
    if (RegOpenKeyExW(tip_key.h, L"LanguageProfile", 0, KEY_READ | view, &langs.h) !=
            ERROR_SUCCESS ||
        !reg_native::exact_subkeys(langs.h, reg_native::supported_languages)) {
      log_msi(hInstall, L"Invalid HKLM TIP LanguageProfile tree after register");
      return false;
    }
    const std::array<std::wstring, 1> expected_profile{
        reg_native::guid_text(hagemi::identity::kProfile)};
    for (const auto& lang : reg_native::supported_languages) {
      reg_native::Key lk;
      if (RegOpenKeyExW(langs.h, lang.c_str(), 0, KEY_READ | view, &lk.h) != ERROR_SUCCESS ||
          !reg_native::exact_subkeys(lk.h, expected_profile)) {
        log_msi(hInstall, L"Missing expected profile under locale " + lang);
        return false;
      }
      if (lang == L"0x00000804") {
        reg_native::Key pk;
        if (RegOpenKeyExW(lk.h, expected_profile[0].c_str(), 0, KEY_READ | view, &pk.h) !=
            ERROR_SUCCESS) {
          log_msi(hInstall, L"Missing 0x00000804 profile leaf key");
          return false;
        }
        if (!reg_native::exact_subkeys(pk.h, std::array<std::wstring, 0>{})) {
          log_msi(hInstall, L"Unexpected subkeys under 0x00000804 profile leaf");
          return false;
        }
        bool desc_ok = true;
        const std::wstring desc = reg_native::value(pk.h, L"Description", desc_ok);
        DWORD enabled = 1, type = 0, bytes = sizeof(enabled);
        const LONG en_rc = RegQueryValueExW(pk.h, L"Enable", nullptr, &type,
                                            reinterpret_cast<BYTE*>(&enabled), &bytes);
        const bool enable_ok =
            reg_native::missing(en_rc) ||
            (en_rc == ERROR_SUCCESS && type == REG_DWORD && bytes == sizeof(enabled) && enabled == 1);
        if (!desc_ok || desc != HAGEMI_PRODUCT_NAME_W || !enable_ok) {
          log_msi(hInstall, L"Invalid 0x00000804 profile metadata (Description='" + desc + L"')");
          return false;
        }
      }
    }
  }

  // Windows Installer deferred Impersonate="no" custom actions run under
  // NT AUTHORITY\SYSTEM (either Session 0 or the caller's session), where
  // interactive desktop CTF/TSF profile manager COM enumeration is unavailable.
  // Interactive COM readback is verified in user sessions by HagemiIME-Launcher.
  DWORD session_id = 0;
  const bool in_session_zero =
      ProcessIdToSessionId(GetCurrentProcessId(), &session_id) && session_id == 0;
  if (in_session_zero || is_local_system_current_process()) {
    log_msi(hInstall, L"LocalSystem/Session-0 MSI service context: verified HKLM dual-view COM + 5-locale TIP + 0x0804 metadata");
    return true;
  }

  // Verify TSF COM profile manager sees Simplified Chinese (0x0804) profile in interactive sessions.
  const auto& clsid = hagemi::identity::kTextService;
  const auto& profile_id = hagemi::identity::kProfile;
  for (int tries = 0; tries < 20; ++tries) {
    ITfInputProcessorProfileMgr* mgr = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(ITfInputProcessorProfileMgr),
                                  reinterpret_cast<void**>(&mgr));
    if (SUCCEEDED(hr) && mgr) {
      TF_INPUTPROCESSORPROFILE p{};
      hr = mgr->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x0804, clsid, profile_id, nullptr, &p);
      bool match = (hr == S_OK && p.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR &&
                    p.langid == 0x0804 && IsEqualGUID(p.clsid, clsid) &&
                    IsEqualGUID(p.guidProfile, profile_id));
      if (!match) {
        IEnumTfInputProcessorProfiles* entries = nullptr;
        if (mgr->EnumProfiles(0, &entries) == S_OK && entries) {
          for (int i = 0; i < 4096; ++i) {
            ULONG n = 0;
            if (entries->Next(1, &p, &n) != S_OK || n != 1) break;
            if (p.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR && p.langid == 0x0804 &&
                IsEqualGUID(p.clsid, clsid) && IsEqualGUID(p.guidProfile, profile_id)) {
              match = true;
              break;
            }
          }
          entries->Release();
        }
      }
      mgr->Release();
      if (match) return true;
    }
    Sleep(200);
  }
  log_msi(hInstall, L"ITfInputProcessorProfileMgr readback did not find Hagemi profile");
  return false;
}

bool delete_own_key_if_present(HKEY hive, const std::wstring& subkey, REGSAM view) {
  reg_native::Key k;
  const LONG rc = RegOpenKeyExW(hive, subkey.c_str(), 0,
                                DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | view, &k.h);
  if (reg_native::missing(rc)) return true;
  if (rc != ERROR_SUCCESS) return false;
  const LONG tree_rc = RegDeleteTreeW(k.h, nullptr);
  RegCloseKey(k.h);
  k.h = nullptr;
  if (tree_rc != ERROR_SUCCESS && !reg_native::missing(tree_rc)) return false;
  const LONG del_rc = RegDeleteKeyExW(hive, subkey.c_str(), view, 0);
  return del_rc == ERROR_SUCCESS || reg_native::missing(del_rc);
}

bool verify_hklm_absent(MSIHANDLE hInstall) {
  const std::wstring cls = clsid_subkey();
  const std::wstring tip = tip_subkey();
  for (reg::Arch arch : {reg::Arch::x64, reg::Arch::x86}) {
    const REGSAM view = reg_native::WindowsRegistrationObserver::view(arch);
    for (const auto& sub : {cls, tip}) {
      reg_native::Key k;
      const LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | view, &k.h);
      if (!reg_native::missing(rc)) {
        log_msi(hInstall, L"Residual HKLM key after unregister: " + sub);
        return false;
      }
    }
  }
  return true;
}

UINT register_tsf_impl(MSIHANDLE hInstall, const fs::path& root) {
  ScopedCom com;
  if (!com.ok()) {
    log_msi(hInstall, L"CoInitializeEx failed");
    return ERROR_INSTALL_FAILURE;
  }
  if (!reg_native::safe_path(root, false)) {
    log_msi(hInstall, L"Refused unsafe install root: " + root.wstring());
    return ERROR_INSTALL_FAILURE;
  }
  const fs::path dll_x64 = root / L"x64" / hagemi::msi::kX64DllNameW;
  const fs::path dll_x86 = root / L"x86" / hagemi::msi::kX86DllNameW;

  BoundedRegistrationLock lock;
  if (!lock.acquired) {
    log_msi(hInstall, L"Timed out waiting for product registration lock");
    return ERROR_INSTALL_FAILURE;
  }

  // Guard: refuse to overwrite any pre-existing foreign DLL under our CLSID.
  for (reg::Arch arch : {reg::Arch::x64, reg::Arch::x86}) {
    bool malformed = false;
    const auto existing = query_hklm_inproc_path(arch, malformed);
    if (existing && !malformed &&
        !hagemi::msi::is_owned_hagemi_dll_path(*existing, arch == reg::Arch::x64)) {
      log_msi(hInstall, L"Refusing to overwrite foreign CLSID target: " + *existing);
      return ERROR_INSTALL_FAILURE;
    }
  }

  if (!invoke_regsvr32(hInstall, dll_x64, reg::Arch::x64, false)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (!invoke_regsvr32(hInstall, dll_x86, reg::Arch::x86, false)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (!verify_hklm_registered(hInstall, root)) {
    return ERROR_INSTALL_FAILURE;
  }
  log_msi(hInstall, L"Successfully registered and verified x64 + x86 TSF/COM for " + root.wstring());
  return ERROR_SUCCESS;
}

UINT unregister_tsf_impl(MSIHANDLE hInstall, const fs::path& root) {
  ScopedCom com;
  if (!com.ok()) {
    log_msi(hInstall, L"CoInitializeEx failed during unregister");
    return ERROR_INSTALL_FAILURE;
  }

  BoundedRegistrationLock lock;
  if (!lock.acquired) {
    log_msi(hInstall, L"Timed out waiting for product registration lock during unregister");
    return ERROR_INSTALL_FAILURE;
  }

  // Guard: never remove a foreign CLSID registration.
  for (reg::Arch arch : {reg::Arch::x64, reg::Arch::x86}) {
    bool malformed = false;
    const auto existing = query_hklm_inproc_path(arch, malformed);
    if (existing && !malformed &&
        !hagemi::msi::is_owned_hagemi_dll_path(*existing, arch == reg::Arch::x64)) {
      log_msi(hInstall, L"Refusing to unregister foreign CLSID target: " + *existing);
      return ERROR_INSTALL_FAILURE;
    }
  }

  // Unregister x86 first, then x64 (reverse of install order).
  const fs::path dll_x86 = root / L"x86" / hagemi::msi::kX86DllNameW;
  const fs::path dll_x64 = root / L"x64" / hagemi::msi::kX64DllNameW;
  if (reg_native::safe_path(dll_x86, true) && reg_native::correct_pe(dll_x86, reg::Arch::x86, true)) {
    (void)invoke_regsvr32(hInstall, dll_x86, reg::Arch::x86, true);
  } else {
    log_msi(hInstall, L"x86 DLL absent during unregister; falling back to scoped registry cleanup");
  }
  if (reg_native::safe_path(dll_x64, true) && reg_native::correct_pe(dll_x64, reg::Arch::x64, true)) {
    (void)invoke_regsvr32(hInstall, dll_x64, reg::Arch::x64, true);
  } else {
    log_msi(hInstall, L"x64 DLL absent during unregister; falling back to scoped registry cleanup");
  }

  // Scoped fallback cleanup strictly restricted to Hagemi's own CLSID and TIP GUID.
  const std::wstring cls = clsid_subkey();
  const std::wstring tip = tip_subkey();
  for (reg::Arch arch : {reg::Arch::x64, reg::Arch::x86}) {
    const REGSAM view = reg_native::WindowsRegistrationObserver::view(arch);
    (void)delete_own_key_if_present(HKEY_LOCAL_MACHINE, tip, view);
    (void)delete_own_key_if_present(HKEY_LOCAL_MACHINE, cls, view);
  }

  if (!verify_hklm_absent(hInstall)) {
    return ERROR_INSTALL_FAILURE;
  }
  log_msi(hInstall, L"Successfully unregistered x86 + x64 TSF/COM and verified HKLM absence");
  return ERROR_SUCCESS;
}

}  // namespace

extern "C" {

UINT __stdcall HagemiStopProductRuntime(MSIHANDLE hInstall) {
  try {
    const bool deferred = MsiGetMode(hInstall, MSIRUNMODE_SCHEDULED) != FALSE;
    const auto root_str = resolve_install_root(hInstall, deferred);
    if (!root_str) {
      log_msi(hInstall, L"HagemiStopProductRuntime: no valid INSTALLFOLDER; skipping");
      return ERROR_SUCCESS;
    }
    const fs::path root(*root_str);
    if (!reg_native::safe_path(root, false)) {
      log_msi(hInstall, L"HagemiStopProductRuntime: directory absent or not yet created; skipping");
      return ERROR_SUCCESS;
    }

    auto pids = find_own_runtime_pids(root);
    if (pids.empty()) {
      log_msi(hInstall, L"HagemiStopProductRuntime: no running own runtime processes");
      return ERROR_SUCCESS;
    }
    log_msi(hInstall, L"HagemiStopProductRuntime: stopping " + std::to_wstring(pids.size()) +
                          L" own runtime process(es), deferred=" + (deferred ? L"1" : L"0"));

    // Step 1: graceful authenticated shutdown if in user session.
    run_graceful_server_quit(root);
    // Step 2: gentle WM_CLOSE to matching own-product process windows.
    for (DWORD pid : pids) {
      WindowCloseCtx ctx{pid};
      EnumWindows(close_matching_windows, reinterpret_cast<LPARAM>(&ctx));
    }
    wait_for_pids(pids, 4000);

    // Step 3: in elevated deferred phase, terminate only stubborn verified
    // own-install-dir executables (never external hosts or upstream Weasel).
    if (deferred) {
      const auto remaining = find_own_runtime_pids(root);
      for (DWORD pid : remaining) {
        ScopedHandle proc(OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid));
        if (proc.valid()) {
          log_msi(hInstall, L"Terminating stubborn own runtime PID=" + std::to_wstring(pid));
          TerminateProcess(proc.h, 0);
          WaitForSingleObject(proc.h, 3000);
        }
      }
    }
    return ERROR_SUCCESS;
  } catch (...) {
    return ERROR_SUCCESS;
  }
}

UINT __stdcall HagemiRegisterTsf(MSIHANDLE hInstall) {
  try {
    const auto root_str = resolve_install_root(hInstall, true);
    if (!root_str) {
      log_msi(hInstall, L"HagemiRegisterTsf: invalid CustomActionData");
      return ERROR_INSTALL_FAILURE;
    }
    return register_tsf_impl(hInstall, fs::path(*root_str));
  } catch (...) {
    return ERROR_INSTALL_FAILURE;
  }
}

UINT __stdcall HagemiRollbackRegisterTsf(MSIHANDLE hInstall) {
  try {
    const auto root_str = resolve_install_root(hInstall, true);
    if (!root_str) return ERROR_SUCCESS;
    log_msi(hInstall, L"HagemiRollbackRegisterTsf: reverting TSF registration");
    (void)unregister_tsf_impl(hInstall, fs::path(*root_str));
    return ERROR_SUCCESS;
  } catch (...) {
    return ERROR_SUCCESS;
  }
}

UINT __stdcall HagemiUnregisterTsf(MSIHANDLE hInstall) {
  try {
    const auto root_str = resolve_install_root(hInstall, true);
    if (!root_str) {
      log_msi(hInstall, L"HagemiUnregisterTsf: invalid CustomActionData");
      return ERROR_INSTALL_FAILURE;
    }
    return unregister_tsf_impl(hInstall, fs::path(*root_str));
  } catch (...) {
    return ERROR_INSTALL_FAILURE;
  }
}

UINT __stdcall HagemiRollbackUnregisterTsf(MSIHANDLE hInstall) {
  try {
    const auto root_str = resolve_install_root(hInstall, true);
    if (!root_str) return ERROR_SUCCESS;
    const fs::path root(*root_str);
    if (reg_native::safe_path(root / L"x64" / hagemi::msi::kX64DllNameW, true) &&
        reg_native::safe_path(root / L"x86" / hagemi::msi::kX86DllNameW, true)) {
      log_msi(hInstall, L"HagemiRollbackUnregisterTsf: restoring TSF registration");
      (void)register_tsf_impl(hInstall, root);
    }
    return ERROR_SUCCESS;
  } catch (...) {
    return ERROR_SUCCESS;
  }
}

}  // extern "C"
