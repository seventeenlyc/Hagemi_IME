# HAGEMI-IME-067: hosted native user TIP API evidence

This is an **experiment on a disposable GitHub-hosted Windows runner only**. It
does not implement or ship a production TIP adapter. It reuses the exact
verified project preview archive from main 3b7ac90c (run 52471700869),
verifies SHA-256 and its recorded member digests, and tests a single
documented Windows API against the real product registration.

- [InstallLayoutOrTip](https://learn.microsoft.com/en-us/windows/win32/tsf/installlayoutortip)
  enables specified layouts or profiles. The documented return type is BOOL;
  use flags 0 with a single fixed product TIP, never the default or clean
  install flags. System32-only DLL resolution.
- [EnableLanguageProfile](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfinputprocessorprofiles-enablelanguageprofile)
  is the current-user TSF alternative; its effect on the Win+Space user list
  must be proven before use, not inferred.
- Full-list writes are restricted to preparing and restoring the disposable
  fixture. The trial product operation only calls the native targeted API once.
  It checks the complete language metadata, order, default override, and
  single product append by ordinal equality. Mismatch is failure; no silent
  production fallback.
- The real installation and ordinary user Medium-IL path remain unverified.
  A successful CI experiment demonstrates the behavior in the observed
  Windows runner account only. Physical keyboard, Win+Space presentation,
  user-token lifecycle and actual first-run integration require separate proof.

The fixture independently pins the product GUID and language, rejects wrong identities before native invocation, and restores the fixture list before unregistering and performs a read-only final snapshot and strict registration absence check after both unregister operations, including a controlled failure after registration.

The native International cmdlets are exercised in Windows PowerShell 5.1. The initial PowerShell 7 run reported a marshaling error before any fixture mutation; do not count it as an API result.

The workflow never publishes assets or uses the owner's PC.
