# HAGEMI-IME-012-RELEASE-DEPENDENCY-AUDIT (Offline Asset Dependency Manifest Audit)

Pure Python 3 standard-library validator for **synthetic** x86/x64 PE import and delay-import
dependency manifests.

## Explicit Scope Disclaimer
- **NOT covered**: Real PE binary parsing, import table extraction from compiled `.dll`/`.exe`
  files, code signing verification, network access, installer execution, or live device checks.
  Real PE forensics and packaging integration are handled separately. This validator resolves only explicit .dll import names in a flat per-architecture inventory, not the Windows loader search order. It cannot establish that a DLL in a different directory is reachable or detect actual loader shadowing. Real PE extraction/integration must handle import-name normalization and directory-aware resolution before release acceptance.

## Input Manifest Schema
```json
{
  "assets": [
    {
      "path": "bin/x64/hagemi_core.dll",
      "arch": "x64",
      "imports": ["kernel32.dll", "user32.dll"],
      "delay_imports": ["winhttp.dll"]
    }
  ]
}
```
- `path`: canonical relative POSIX path (`/` separators only). Rejects empty strings, leading
  `/` or `//`, Windows drive letters (`C:`), backslashes (`\`), `.` / `..` segments, trailing
  slash/dot/space, control characters, and `<>:"|?*`.
- Paths use printable ASCII and bounded segment/total lengths; leading/trailing space in any segment and Windows reserved device names are rejected.
- `arch`: `"x86"` or `"x64"`.
- `imports` / `delay_imports`: optional arrays of explicit .dll basenames (no path separators or Windows reserved names). Duplicate JSON members, unknown fields, invalid field types, all JSON number literals, empty assets and oversized input are schema errors. Limits: 4 MiB input, 4,096 assets, 4,096 entries per dependency array, 100,000 total dependency entries. An otherwise valid manifest is a declaration, not evidence of real binaries.

## Checks Enforced
1. **Same-architecture dependency (`CROSS_ARCH_IMPORT`)**: `x86` cannot depend on `x64`-only DLLs and vice versa.
2. **Missing dependency (`MISSING_DEPENDENCY`)**: every non-allowlisted import or delay-import must exist in `assets` under the same architecture.
3. **Duplicates (`DUPLICATE_ASSET`, `DUPLICATE_DEPENDENCY`)**: case-insensitive path and `(arch, basename)` collision checks.
4. **Illegal paths (`INVALID_PATH`, `PATH_TYPE_CONFLICT`)**: strict relative path validation and case-insensitive rejection of files that occupy another asset's parent directory, including across architectures.
5. **Invalid dependency names and system collisions (`INVALID_DEPENDENCY`, `SYSTEM_NAME_COLLISION`)**: reject invalid DLL names and packaged system-name assets.
6. **Explicit system allowlist (`SYSTEM_DLL_ALLOWLIST`)**: frozen, auditable set of standard Windows system DLLs and exact MSVC/MinGW API-Set contracts. **No wildcards or regex prefix matching.** Bundled assets by these system names are rejected as ambiguous. Unknown DLLs (including fake `api-ms-win-*` names) must appear explicitly in `assets` or are rejected.
7. **Cycle detection (`IMPORT_CYCLE`, `DELAY_IMPORT_CYCLE`)**: deterministic iterative strongly connected component detection per architecture. One representative cycle path per cyclic component for ordinary imports and, separately, for a component containing a delay-import edge on a cycle. It deliberately does not enumerate every elementary cycle (which can be exponential). JSON and text escape invalid path contents.

## CLI Usage & Exit Codes
```bash
python3 scripts/preview_dependency_audit.py manifest.json --format json
python3 scripts/preview_dependency_audit.py manifest.json --format text
```
- `0`: PASS (`finding_count == 0`)
- `1`: FAIL (one or more audit findings)
- `2`: Input/CLI/JSON schema error

Identical inputs (even if asset arrays are reordered) produce byte-for-byte identical UTF-8/LF JSON/text reports on Windows and Linux. Cycle findings identify the declared path of the canonical representative asset.

## Running Tests
```bash
python3 -m unittest discover -s tests -p "test_preview_dependency_audit.py" -v
```


### Observed hosted native preview system imports

The real preview staging audit of main commit e8b582996d39167b86c328e8f36d7f7d804a8f3d4591213961ea2c219cfe8985 (run 52245111765) discovered nine exact additional names, 42 import occurrences across both architectures. The list is explicit, rejects system name shadowing and still rejects unknown API-set names. The hosted Windows proof resolves each via LoadLibraryExW with LOAD_LIBRARY_SEARCH_SYSTEM32 in both x86 and x64 processes, checks the resolved system image, PE machine, and Microsoft signature; no Hagemi or other project binary is loaded. API-set contracts are resolved by the OS rather than searched as physical DLLs. The proof characterizes the tested runner, not every target Windows build or full runtime loading closure; no system DLL is redistributed.

References: [Microsoft API sets](https://learn.microsoft.com/windows/win32/apiindex/windows-apisets), [LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw), [Windows DLL search order](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order).
