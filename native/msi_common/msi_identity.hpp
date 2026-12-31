#pragma once
// Shared Windows Installer (MSI) identity and pure path/argument helpers.
// Header-only and cross-platform testable without Win32 side effects.
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace hagemi::msi {

// Deterministic UUIDv5 derived from hagemi::identity::kTextService and
// "hagemi.ime.windows-installer.upgrade-code.v1". Never change across versions.
inline constexpr wchar_t kUpgradeCodeW[] = L"{2A2B4CDF-069E-5D3A-9D00-FEA122824710}";
inline constexpr char kUpgradeCodeA[] = "{2A2B4CDF-069E-5D3A-9D00-FEA122824710}";

// Fixed product-specific TIP profile token for Simplified Chinese (0x0804).
inline constexpr wchar_t kProductTipTokenW[] =
    L"0x0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}";

inline constexpr wchar_t kInstallFolderKeyW[] = L"INSTALLFOLDER=";
inline constexpr wchar_t kX64DllNameW[] = L"HagemiIMEx64.dll";
inline constexpr wchar_t kX86DllNameW[] = L"HagemiIME.dll";

inline bool is_ascii_alpha(wchar_t ch) noexcept {
  return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

inline wchar_t ascii_lower(wchar_t ch) noexcept {
  return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
}

inline bool iequals_ascii(std::wstring_view a, std::wstring_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
  }
  return true;
}

// Validate and normalize an absolute Windows drive path (e.g.,
// "C:\Program Files\HagemiIME\" -> "C:\Program Files\HagemiIME").
// Rejects empty strings, UNC/device paths, forward slashes, control chars,
// relative segments ("." / ".."), embedded colons, and drive roots ("C:\").
inline std::optional<std::wstring> normalize_install_root(std::wstring_view raw) {
  if (raw.size() < 4 || raw.size() > 240) return std::nullopt;
  for (wchar_t ch : raw) {
    if (ch < 0x20 || ch == L'/' || ch == L'"' || ch == L'*' || ch == L'?' ||
        ch == L'<' || ch == L'>' || ch == L'|') {
      return std::nullopt;
    }
  }
  if (!is_ascii_alpha(raw[0]) || raw[1] != L':' || raw[2] != L'\\') {
    return std::nullopt;
  }
  std::wstring out(raw);
  while (out.size() > 3 && out.back() == L'\\') {
    out.pop_back();
  }
  if (out.size() <= 3) return std::nullopt;  // Refuse bare drive root (e.g. C:\)

  // Validate each path component after "X:\".
  std::size_t pos = 3;
  std::size_t component_count = 0;
  while (pos < out.size()) {
    const std::size_t next = out.find(L'\\', pos);
    const std::size_t end = (next == std::wstring::npos) ? out.size() : next;
    const std::wstring_view seg(out.data() + pos, end - pos);
    if (seg.empty() || seg == L"." || seg == L".." ||
        seg.find(L':') != std::wstring_view::npos) {
      return std::nullopt;
    }
    if (seg.back() == L' ' || seg.back() == L'.') {
      return std::nullopt;
    }
    ++component_count;
    if (next == std::wstring::npos) break;
    pos = next + 1;
  }
  if (component_count == 0) return std::nullopt;
  return out;
}

inline std::optional<std::wstring> build_custom_action_data(std::wstring_view install_root) {
  const auto normalized = normalize_install_root(install_root);
  if (!normalized) return std::nullopt;
  return std::wstring(kInstallFolderKeyW) + *normalized;
}

inline std::optional<std::wstring> parse_install_root_from_data(std::wstring_view data) {
  const std::wstring_view prefix(kInstallFolderKeyW);
  if (data.size() <= prefix.size() || data.substr(0, prefix.size()) != prefix) {
    return std::nullopt;
  }
  const std::wstring_view value = data.substr(prefix.size());
  if (value.find(L';') != std::wstring_view::npos) return std::nullopt;
  return normalize_install_root(value);
}

// Check whether an existing COM InprocServer32 path belongs to Hagemi IME's
// own TSF DLL filename for the specified architecture (e.g. during upgrade or
// migration from a prior directory). Rejects any unrelated DLL filename.
inline bool is_owned_hagemi_dll_path(std::wstring_view path, bool is_x64) {
  const auto normalized = normalize_install_root(path);
  if (!normalized) return false;
  const std::size_t sep = normalized->find_last_of(L'\\');
  if (sep == std::wstring::npos || sep + 1 >= normalized->size()) return false;
  const std::wstring_view file(normalized->data() + sep + 1, normalized->size() - sep - 1);
  return iequals_ascii(file, is_x64 ? kX64DllNameW : kX86DllNameW);
}

// Derive the installation root from a launcher executable located at
// "<install_root>\x64\HagemiIME-Launcher.exe".
inline std::optional<std::wstring> install_root_from_launcher_path(std::wstring_view exe_path) {
  const auto normalized = normalize_install_root(exe_path);
  if (!normalized) return std::nullopt;
  const std::size_t last_sep = normalized->find_last_of(L'\\');
  if (last_sep == std::wstring::npos) return std::nullopt;
  const std::wstring_view exe_name(normalized->data() + last_sep + 1,
                                   normalized->size() - last_sep - 1);
  if (!iequals_ascii(exe_name, L"HagemiIME-Launcher.exe")) return std::nullopt;

  const std::wstring_view arch_path(normalized->data(), last_sep);
  const std::size_t prev_sep = arch_path.find_last_of(L'\\');
  if (prev_sep == std::wstring::npos) return std::nullopt;
  const std::wstring_view arch_name = arch_path.substr(prev_sep + 1);
  if (!iequals_ascii(arch_name, L"x64")) return std::nullopt;

  return normalize_install_root(arch_path.substr(0, prev_sep));
}

}  // namespace hagemi::msi
