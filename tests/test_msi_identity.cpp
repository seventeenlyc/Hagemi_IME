#include <cstdlib>
#include <iostream>
#include "msi_common/msi_identity.hpp"

namespace {

void check(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::abort();
  }
}

}  // namespace

int main() {
  using namespace hagemi::msi;

  // Valid install root normalization
  auto p1 = normalize_install_root(LR"(C:\Program Files\HagemiIME\)");
  check(p1 && *p1 == LR"(C:\Program Files\HagemiIME)", "strip trailing slash");
  auto p2 = normalize_install_root(LR"(D:\Apps\HagemiIME\\\)");
  check(p2 && *p2 == LR"(D:\Apps\HagemiIME)", "strip multiple trailing slashes");
  auto p3 = normalize_install_root(LR"(C:\HagemiIME)");
  check(p3 && *p3 == LR"(C:\HagemiIME)", "single subfolder valid");

  // Invalid install roots
  check(!normalize_install_root(L""), "empty rejected");
  check(!normalize_install_root(LR"(C:\)"), "bare drive root rejected");
  check(!normalize_install_root(LR"(C:\Program Files\..\HagemiIME)"), "dotdot rejected");
  check(!normalize_install_root(LR"(C:\Program Files\.\HagemiIME)"), "dot segment rejected");
  check(!normalize_install_root(LR"(\\server\share\HagemiIME)"), "UNC rejected");
  check(!normalize_install_root(LR"(C:/Program Files/HagemiIME)"), "forward slash rejected");
  check(!normalize_install_root(LR"(C:\Program Files\HagemiIME:ads)"), "ADS colon rejected");
  check(!normalize_install_root(LR"(C:\Program Files\HagemiIME )"), "trailing space segment rejected");
  check(!normalize_install_root(LR"(C:\Program Files\HagemiIME.)"), "trailing dot segment rejected");
  check(!normalize_install_root(LR"(C:\Program Files\Hagemi"IME)"), "quote rejected");

  // CustomActionData round-trip & injection rejection
  auto cad = build_custom_action_data(LR"(C:\Program Files\HagemiIME\)");
  check(cad && *cad == LR"(INSTALLFOLDER=C:\Program Files\HagemiIME)", "build CustomActionData");
  auto parsed = parse_install_root_from_data(*cad);
  check(parsed && *parsed == LR"(C:\Program Files\HagemiIME)", "parse CustomActionData");
  check(!parse_install_root_from_data(LR"(OTHER=C:\Program Files\HagemiIME)"), "wrong key rejected");
  check(!parse_install_root_from_data(LR"(INSTALLFOLDER=C:\Program Files\HagemiIME;EXTRA=1)"),
        "semicolon injection rejected");

  // Owned DLL filename checks (for safe upgrade/migration guards)
  check(is_owned_hagemi_dll_path(LR"(C:\Program Files\HagemiIME\x64\HagemiIMEx64.dll)", true),
        "flat x64 dll owned");
  check(is_owned_hagemi_dll_path(LR"(C:\Program Files\HagemiIME\active\x64\hagemiimex64.DLL)", true),
        "legacy active x64 dll owned");
  check(is_owned_hagemi_dll_path(LR"(C:\Program Files\HagemiIME\x86\HagemiIME.dll)", false),
        "flat x86 dll owned");
  check(!is_owned_hagemi_dll_path(LR"(C:\Program Files\HagemiIME\x64\HagemiIME.dll)", true),
        "x86 dll name rejected for x64");
  check(!is_owned_hagemi_dll_path(LR"(C:\Program Files\Weasel\weaselx64.dll)", true),
        "upstream weasel dll rejected");
  check(!is_owned_hagemi_dll_path(LR"(C:\Windows\System32\evil.dll)", false),
        "unrelated dll rejected");

  // Launcher path -> install root resolution
  auto root = install_root_from_launcher_path(LR"(C:\Program Files\HagemiIME\x64\HagemiIME-Launcher.exe)");
  check(root && *root == LR"(C:\Program Files\HagemiIME)", "launcher resolves flat install root");
  check(!install_root_from_launcher_path(LR"(C:\Program Files\HagemiIME\x86\HagemiIME-Launcher.exe)"),
        "x86 folder rejected for x64 launcher");
  check(!install_root_from_launcher_path(LR"(C:\Program Files\HagemiIME\HagemiIME-Launcher.exe)"),
        "missing x64 parent rejected");
  check(!install_root_from_launcher_path(LR"(C:\x64\HagemiIME-Launcher.exe)"),
        "drive root parent rejected");
  check(!install_root_from_launcher_path(LR"(C:\Program Files\HagemiIME\x64\other.exe)"),
        "wrong exe name rejected");

  std::cout << "test_msi_identity PASS\n";
  return 0;
}
