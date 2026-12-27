# HAGEMI-IME-018-PACKAGE (Asset Manifest Validator & Experimental NSIS Slice)

Offline, deterministic Windows installer staging/packaging prototype.

## Safety Disclaimer
- **Experimental prototype ONLY**: generates a non-transactional staging script
  (`hagemi_ime_experimental.nsi`) with **NO** registry writes, **NO** TSF registration,
  **NO** autostart entries, and **NO** install/uninstall/upgrade logic.
- **NOT** a production system IME installer. Formal installer transactions are integrated later.
- Zero dependency on `WeaselSetupx64.exe` or legacy install scripts.

## Reuse & Architecture
- Directly reuses `scripts/preview_dependency_audit.py` (`SYSTEM_DLL_ALLOWLIST`,
  `validate_asset_path`, `audit_manifest`) without modifying it.
- Pure Python 3 stdlib PE32 (x86) and PE32+ (x64) parser (`parse_pe_metadata`) reads real
  DOS/PE/COFF/Optional headers, section tables, import tables, and delay-import tables.
- Enforces:
  - Canonical relative source/target paths (no `..`, drive letters, UNC, backslashes)
  - Duplicate source/target path detection (case-insensitive)
  - File-vs-directory prefix collision (`PATH_TYPE_CONFLICT`)
  - Exact bytes used for PE inspection and SHA-256; staged bytes are re-hashed, and staging refuses any existing directory
  - Bounds/import terminator checks, strict schema and duplicate JSON keys, symlink/reparse refusal
  - Import and delay-import descriptors and DLL names must be wholly inside both the declared `VirtualSize` and the initialized `SizeOfRawData` of a unique section; raw alignment padding and virtual zero-fill are not trusted metadata. This conservative rule follows the [Microsoft PE format section-header definitions](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#section-table-section-headers), not a complete emulation of Windows loader behavior.
  - Third-party license file must be included explicitly in the staging spec
  - Declared arch vs actual PE machine/magic match (`ARCH_MISMATCH`)
  - Same-arch import/delay-import, missing deps, explicit Windows system DLL allowlist, cycle detection
  - Third-party license ID & existing license file verification (`MISSING_LICENSE`)
- Any finding blocks staging/packaging (exit code `1`).

## Pinned NSIS Toolchain
- `installer/nsis_toolchain.lock.json` pins **NSIS 3.13** with official SourceForge portable ZIP provenance and Tauri immutable mirror.
- `installer/build_experimental_package.ps1` provides the Windows hosted runner entry (`makensis.exe /V3 /WX`).
- **Unverified in offline Linux sandbox**: actual pinned portable ZIP download/hash verification and `makensis.exe` execution; separate hosted verification is required. The lock hashes the complete portable NSIS archive and also cross-checks the secondary archive SHA-1 and NSIS.exe stub digest from the Tauri bundler manifest, plus SHA-256 of the actual Bin/makensis.exe member independently read from the verified ZIP, not an arbitrary compiler on PATH. The build entry rejects non-hosted environments, extracts only the verified tool in runner scratch, compiles without executing the generated package.

## Running Tests
```bash
python3 -m unittest discover -s tests -p "test_installer_package_slice.py" -v
```
An explicit per-file input spec is required. This is a generic experimental validator, not yet a final production inventory or verified dependency/license closure for real Weasel artifacts. The exact production inventory, actual hosted binary audit and real installer transactions remain separate gates. No generated package is executed by this slice.

Lock 3.13 rather than the earlier proposed 3.10: upstream reports elevated-installer fixes in 3.11 and 3.12 (https://sourceforge.net/p/nsis/news/); use the fixed release for later elevated installer work. The Tauri release asset supplies the expected SHA-256 for its mirror of the original portable ZIP and Tauri bundler publishes the corresponding archive SHA-1/NSIS.exe stub hash; a failed archive or compiler check always stops compilation. No setup program is installed or executed.
