# Hagemi runtime identity, preview stage

This stage separates the **runtime namespace**, not the complete installation.
It is still an isolated developer preview, not a supported installer or a
side-by-side production acceptance result.

- Source of product-specific GUIDs and runtime names: `native/HagemiProductIdentity.hpp`.
  Native source, setup stub and both Windows test executables use the same header. Six product GUIDs include the candidate UI element, separate from upstream UI-less hosts.
  The Windows standard `GUID_LBI_INPUTMODE` and system category identifiers are
  intentionally unchanged: [TF_LANGBARITEMINFO](https://learn.microsoft.com/en-us/windows/win32/api/ctfutb/ns-ctfutb-tf_langbariteminfo).
- Product registry input root: `HKLM/HKCU\Software\HagemiIME\InputMethod`.
  Machine reads select the 64-bit view. User data defaults to
  `%APPDATA%\HagemiIME\Rime`, logs to `%TEMP%\hagemi.ime`. Rime distribution and
  update/log identities no longer borrow upstream values. UI state uses the new
  product identifier.
- New pipe/window/deployer/instance identifiers; pipe name includes the current
  Windows session. This is a name separation, not a proof of authenticated IPC.
- Both automatic/manual upstream updating and the legacy automatic server
  launcher are disabled. Manual isolated startup is still used for CI.
- Original setup exe has a no-side-effect unsupported entry point;
  legacy install/uninstall, start/stop and schema-config batches fail immediately; compiling the original
  NSIS script errors. The upstream language-profile migration and elevation helper are inert stubs; the profile script is not copied by the native build. No installed system directory files are touched by the patch.
- The schema-download button is disabled and its handler is a no-op; build-time recipe fetch is separate. Both language-bar menu paths suppress retired update/restart commands, and the TSF handler rejects those IDs even if supplied directly. The independent server command line rejects case-insensitive/quoted /update before starting. Upstream help/wiki hyperlinks and the nonfunctional server tray update entry remain for later branding removal. The original WinSparkle binary may still be present in the developer ZIP but is not initialized or called.
- Hosted smoke checks new COM registration paths separately for x86/x64,
  Apartment threading, absence of the prior COM/TIP keys before, during and after the isolated test, verifies the retired setup executable returns unsupported,
  verifies the exact registered profile description (the API takes a WCHAR count, not byte length), checks retired quoted/case-insensitive update commands, and existing synthetic input path. TSF unregister first uses its API, then removes only the new own-CLSID TIP subtree in explicit HKLM/current-user 32/64 registry views if the API leaves metadata. A cleanup failure is reported; the original TIP parent and old Weasel identifiers are never removed. A static guard checks actual patched source.

Remaining before installer: independent executable/DLL filenames and registered
installation paths, independent ARP/autostart and upgrade/rollback/uninstall,
native authenticated IPC/ACL review (including multi-user sessions), genuine
side-by-side test with upstream installed, actual PE imports and data/third-party
license/source closure, signing and release approval. The developer ZIP is
still not an installer. Never run the upstream install commands.
