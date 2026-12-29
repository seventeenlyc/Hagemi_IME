"""Check the actual prepared source, not a patch-text substring audit.

This is a preview-only source guard. It does not certify a complete installer,
runtime IPC authentication, or the absence of unrelated upstream identifiers.
"""
import argparse
from pathlib import Path
import re
import uuid


def read(root, path):
    return (root / path).read_text(encoding="utf-8-sig")


def check(repo, vendor):
    header = read(repo, "native/HagemiProductIdentity.hpp")
    if header != read(vendor, "include/HagemiProductIdentity.hpp"):
        raise ValueError("Runtime identity header differs from test identity")
    names = ("kTextService", "kProfile", "kLangBarLegacy", "kDisplayAttribute", "kPreservedMode",
             "kCandidateListUi")
    legacy = {
        uuid.UUID(s) for s in (
            "A3F4CDED-B1E9-41EE-9CA6-7B4D0DE6CB0A",
            "3D02CAB6-2B8E-4781-BA20-1C9267529467",
            "341F9E3A-B8AD-499D-936C-48701E329FB2",
            "2AC87E79-3260-4B32-9DEA-F8390976C20B",
            "0BD899FC-A8F7-4B42-A96D-CEC7C50E0EAE",
            "36C3C795-7159-45AA-AB12-30229A51DBD3",
        )
    }
    guids = {}
    for name in names:
        match = re.search(r"inline constexpr GUID " + name + r"\{([^;]+)\};", header)
        if not match:
            raise ValueError("Missing product GUID " + name)
        values = [int(n, 16) for n in re.findall(r"0x([0-9a-fA-F]+)", match.group(1))]
        if len(values) != 11:
            raise ValueError("Malformed product GUID " + name)
        guids[name] = uuid.UUID(fields=(*values[:5], int.from_bytes(bytes(values[5:]), "big")))
    if len(set(guids.values())) != len(names) or set(guids.values()) & legacy:
        raise ValueError("Product GUID is duplicated or upstream")
    for file in ("native/HagemiPreviewTestHost.cpp", "native/HagemiTsfRegistrationSmoke.cpp"):
        t = read(repo, file)
        if file.endswith("HagemiPreviewTestHost.cpp") and ("HAGEMI_PANEL_W" not in t or 'L"WeaselPanel"' in t):
            raise ValueError("Selection fixture must use product panel identity")
        if not all("hagemi::identity::" + n in t for n in names[:2]):
            raise ValueError("Smoke host not using central GUIDs")
    smoke = read(repo, "scripts/test_weasel_isolated.ps1")
    if "$clsid = '{" + str(guids["kTextService"]).upper() + "}'" not in smoke:
        raise ValueError("PowerShell registration check GUID differs")
    g = read(vendor, "WeaselTSF/Globals.cpp")
    for n in names[:-1]:
        if "hagemi::identity::" + n not in g:
            raise ValueError("TSF omitted central GUID " + n)
    candidate = read(vendor, "WeaselTSF/CandidateList.cpp")
    get_guid = re.search(r"STDMETHODIMP CCandidateList::GetGUID\(GUID\* pguid\) \{(.*?)\n\}", candidate, re.S)
    if (not get_guid or not re.search(r"\*pguid\s*=\s*hagemi::identity::kCandidateListUi\s*;", get_guid.group(1))
            or "0x36c3c795" in candidate.lower()):
        raise ValueError("Candidate UI element must use the independent product GUID")
    system = re.search(r"const GUID GUID_LBI_INPUTMODE = \{([^;]+)\};", g)
    expected = [0x2C77A81E, 0x41CC, 0x4178, 0xA3, 0xA7, 0x5F, 0x8A, 0x98, 0x75, 0x68, 0xE6]
    if not system or [int(n, 16) for n in re.findall(r"0x([0-9a-fA-F]+)", system.group(1))] != expected:
        raise ValueError("Windows standard input-mode item GUID must remain intact")
    # Targeted runtime namespaces and entry points, allowing only non-runtime
    # upstream attribution/translation strings. Do not assert full identity separation.
    files = (
        "include/WeaselConstants.h", "include/WeaselUtility.h", "include/WeaselIPC.h",
        "WeaselTSF/WeaselTSF.cpp", "WeaselTSF/LanguageBar.cpp", "WeaselTSF/dllmain.cpp",
        "RimeWithWeasel/WeaselUtility.cpp", "RimeWithWeasel/RimeWithWeasel.cpp",
        "WeaselIPCServer/WeaselServerImpl.cpp", "WeaselDeployer/Configurator.cpp",
        "WeaselDeployer/WeaselDeployer.cpp", "WeaselDeployer/SwitcherSettingsDialog.cpp",
        "WeaselServer/WeaselServerApp.cpp", "WeaselServer/WeaselServerApp.h",
        "WeaselServer/WeaselServer.cpp", "WeaselUI/WeaselPanel.cpp",
        "WeaselSetup/WeaselSetup.cpp", "WeaselSetup/imesetup.cpp",
        "WeaselTSF/Globals.cpp", "WeaselTSF/Register.cpp", "WeaselTSF/Server.cpp",
        "WeaselTSF/CandidateList.cpp", "WeaselTSF/DisplayAttributeInfo.cpp", "WeaselServer/WeaselService.h",
    )
    banned = ('software\\\\rime', 'software\\\\wow6432node\\\\rime', 'rime.weasel',
              '%appdata%\\\\rime', 'weaselnamedpipe', 'weaselipcwindow_1.0',
              'furandōru-sukāretto', 'l"weaseldeployermutex"', 'l"weaseldeployerexclusivemutex"',
              'win_sparkle_init(', 'win_sparkle_check_update', 'win_sparkle_cleanup(',
              'weaselinputservice', 'weasel display attribute input')
    for file in files:
        source = read(vendor, file).lower()
        for value in banned:
            if value in source:
                raise ValueError(f"Original runtime identity in {file}: {value}")
    ipc = read(vendor, "include/WeaselIPC.h")
    if not all(x in ipc for x in ("HAGEMI_PIPE_W", "HAGEMI_IPC_WINDOW_W", "ProcessIdToSessionId")):
        raise ValueError("Missing Hagemi product/session namespace")
    checked = read(vendor, "WeaselSetup/WeaselSetup.cpp")
    entry = re.search(r"int WINAPI _tWinMain\([^)]*\) \{(.*?)\n\}", checked, re.S)
    if not entry or re.sub(r"//[^\n]*", "", entry.group(1)).strip() != "return ERROR_NOT_SUPPORTED;":
        raise ValueError("Retired setup entrypoint must be unconditional")
    for path in ("output/install.bat", "output/uninstall.bat", "output/start_service.bat",
                 "output/stop_service.bat", "output/rime-install-config.bat"):
        first = read(vendor, path).splitlines()[:3]
        if first[0] != "@echo off" or first[2] != "exit /b 1":
            raise ValueError("Legacy install batch must exit before executing: " + path)
    if '!error "Hagemi preview:' not in read(vendor, "output/install.nsi").splitlines()[1]:
        raise ValueError("Legacy NSIS installer build must be blocked")
    for path in ("WeaselTSF/WeaselTSF.cpp", "WeaselTSF/LanguageBar.cpp"):
        if "start_service.bat" in read(vendor, path):
            raise ValueError("Legacy server launcher in TSF")
    lang = read(vendor, "WeaselTSF/LanguageBar.cpp")
    if not re.search(r"case ID_WEASELTRAY_RERUN_SERVICE:\s*case ID_WEASELTRAY_CHECKUPDATE:\s*return;", lang):
        raise ValueError("Both retired command handlers must return immediately")
    install_dir = re.search(r"static std::wstring GetHagemiInstallDir\(\) \{(.*?)\n\}", lang, re.S)
    root_dir = re.search(r"std::wstring WeaselTSF::_GetRootDir\(\) \{(.*?)\n\}", lang, re.S)
    install_menu = re.search(r"case ID_WEASELTRAY_INSTALLDIR:(.*?)\bbreak;", lang, re.S)
    if (not install_dir or not install_menu or not root_dir or
            root_dir.group(1).strip() != "return GetHagemiInstallDir();" or
            "GetModuleFileNameW(g_hInst, module_path, _countof(module_path))" not in install_dir.group(1) or
            "length >= _countof(module_path)" not in install_dir.group(1) or
            "if (!g_hInst) return {};" not in install_dir.group(1) or
            not all(name in install_dir.group(1) for name in ("HagemiIMEx64.dll", "HagemiIME.dll")) or
            "dir = GetHagemiInstallDir();" not in install_menu.group(1) or
            "open(dir);" not in install_menu.group(1) or
            "RegGetStringValue" in install_menu.group(1) or "GetWeaselRegName" in lang):
        raise ValueError("Install-folder menu must resolve the loaded Hagemi TSF module, not legacy registry")
    click = re.search(r"STDMETHODIMP CLangBarItemButton::OnClick\(.*?\n\}", lang, re.S)
    if not click:
        raise ValueError("Missing modern language menu")
    for cmd in ("ID_WEASELTRAY_RERUN_SERVICE", "ID_WEASELTRAY_CHECKUPDATE"):
        marker = f"DeleteMenu(popupMenu, {cmd}, MF_BYCOMMAND);"
        if not (0 <= click.group().find(marker) < click.group().find("TrackPopupMenuEx(")):
            raise ValueError("Retired command remains visible in modern language menu: " + cmd)
    server_main = read(vendor, "WeaselServer/WeaselServer.cpp")
    update_tokens = ("CommandLineToArgvW(GetCommandLineW(), &argc)",
                     '_wcsicmp(argv[i], L"/update") == 0',
                     "LocalFree(argv);", "if (retired_update) return ERROR_NOT_SUPPORTED;")
    if (not all(token in server_main for token in update_tokens) or
            server_main.index(update_tokens[-1]) >= server_main.index("LoadWeaselLogLevelFromRegistry();")):
        raise ValueError("Quoted/case-insensitive retired update command must be rejected before startup")
    setup_project = read(vendor, "WeaselSetup/WeaselSetup.vcxproj")
    if "CopyLanguageProfile" in setup_project or "WeaselLanguageProfile.ps1" in setup_project:
        raise ValueError("Retired language-profile script must not be copied during build")
    if read(vendor, "WeaselSetup/WeaselLanguageProfile.ps1").splitlines() != [
            "# Hagemi preview: retired upstream language-profile migration.",
            'throw "Hagemi preview: legacy language-profile migration is unsupported."']:
        raise ValueError("Retired language-profile script must be an inert stub")
    if read(vendor, "output/sudo.js").splitlines() != [
            "// Hagemi preview: legacy elevation helper is retired.",
            'WScript.Echo("Hagemi preview: legacy elevation is unsupported.");',
            "WScript.Quit(50);"]:
        raise ValueError("Retired elevation helper must be an inert stub")
    chooser = read(vendor, "WeaselDeployer/SwitcherSettingsDialog.cpp")
    match = re.search(r"LRESULT SwitcherSettingsDialog::OnGetSchemata\([^)]*\) \{(.*?)\n\}", chooser, re.S)
    if (not match or re.sub(r"//[^\n]*", "", match.group(1)).strip() != "return 0;" or
            "get_schemata_.EnableWindow(FALSE);" not in chooser or "rime-install.bat" in chooser):
        raise ValueError("Legacy schema acquisition must be disabled in handler and UI")
    if "copy %WEASEL_ROOT%\\plum\\rime-install.bat" in read(vendor, "build.bat"):
        raise ValueError("Legacy runtime schema installer must not be copied")
    register = read(vendor, "WeaselTSF/Register.cpp")
    if ("static_cast<ULONG>(text_service_desc.size())" not in register or
            "text_service_desc.size() * sizeof(wchar_t)" in register):
        raise ValueError("RegisterProfile description length must count WCHAR elements")
    description_smoke = read(repo, "native/HagemiTsfRegistrationSmoke.cpp")
    if not all(token in description_smoke for token in (
            "GetLanguageProfileDescription(", "HAGEMI_PRODUCT_NAME_W",
            "SysStringLen(description) == expectedLength", "std::wmemcmp(")):
        raise ValueError("Hosted registration smoke must verify exact product description")
    server = read(vendor, "WeaselTSF/Server.cpp")
    # API cleanup is first; targeted fallback must construct the full product
    # GUID subkey and open exactly that subtree, never delete a parent TIP key.
    required = ("StringFromGUID2(c_clsidTextService, clsid", ' + clsid;',
                "RegOpenKeyExW(hive, own_tip_path.c_str()", "RegDeleteTreeW(key, nullptr)",
                "RegDeleteKeyExW(hive, own_tip_path.c_str(), view, 0)",
                "{HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}", "{KEY_WOW64_64KEY, KEY_WOW64_32KEY}")
    if not all(token in register for token in required) or "c_szTipKeyPrefix" in register:
        raise ValueError("Missing narrowly scoped own-TIP cleanup")
    if "return UnregisterServer() ? S_OK : E_FAIL;" not in server:
        raise ValueError("Unregister must propagate own-TIP cleanup failure")
    if "UnregisterProfiles();" not in server:
        raise ValueError("Missing TSF API unregister")
    if "if (!IsEqualCLSID(rclsid, c_clsidTextService)) return CLASS_E_CLASSNOTAVAILABLE;" not in server:
        raise ValueError("Class factory must reject non-Hagemi CLSID")
    print("Hagemi runtime identity source guard PASS (not installer acceptance)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--vendor", type=Path, required=True)
    args = parser.parse_args()
    check(args.repo, args.vendor)
