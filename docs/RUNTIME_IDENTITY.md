# Hagemi runtime identity, preview stage

This stage separates the **runtime namespace**, not the complete installation.
It is still an isolated developer preview, not a supported installer or a
side-by-side production acceptance result.

- Source of product-specific GUIDs and runtime names: `native/HagemiProductIdentity.hpp`.
  Native source, setup stub and both Windows test executables use the same header.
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
  legacy install/uninstall batches fail immediately; compiling the original
  NSIS script errors. No installed system directory files are touched by the patch.
- Hosted smoke checks new COM registration paths separately for x86/x64,
  absence of the prior COM/TIP keys before, during and after the isolated test,
  and existing synthetic input path. A static guard checks actual patched source.

Remaining before installer: independent executable/DLL filenames and registered
installation paths, independent ARP/autostart and upgrade/rollback/uninstall,
native authenticated IPC/ACL review (including multi-user sessions), genuine
side-by-side test with upstream installed, actual PE imports and data/third-party
license/source closure, signing and release approval. The developer ZIP is
still not an installer. Never run the upstream install commands.
