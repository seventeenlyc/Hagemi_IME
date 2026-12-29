# HAGEMI-IME-065-USER-TIP

Standalone pure snapshot planner and conditional-append adapter contract. No real Windows language-list commands, registration, installer, or service invocation. Identity is checked against `native/HagemiProductIdentity.hpp`:
`0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}`.

Only explicit existing zh-CN / zh-Hans / zh-Hans-CN entries qualify. Other tags never qualify merely because a TIP begins with 0804. A single existing product occurrence within a qualified entry is idempotent; duplicate/wrong-entry occurrences and ambiguous targets are refused. Null default override remains distinct from an empty string. Existing entries, order and TIP strings are preserved exactly.

The snapshot is a **projection** (DefaultTip + ordered LanguageTag and InputMethodTips). A real adapter must additionally preserve the entire underlying language-list object and all metadata (handwriting, spelling, etc.) without resetting it. `CompareAndAppend(baseline, expected)` must atomically compare full relevant state and reverify registration, then append once, or return Conflict / RegistrationNotVerified / NotSupported without mutation. A simple reread followed by unconditional whole-list replacement does not meet this contract. This PR supplies no real adapter; if Windows cannot provide the requisite operation, integration must refuse rather than claim concurrency safety. Full read-back projection is required after Applied.

`Success` is true only for Appended and AlreadyPresent. `WriteAttempted` indicates conditional adapter invocation; `WroteList` is null if the write outcome is unknown (including exceptions after partial side effects). No automatic rollback/overwrite follows an ambiguous result. Real device, actual Windows API, current-user enablement, and first-run integration remain unverified.

Hosted Windows PowerShell 5.1 and 7 run 18 synthetic scenarios; no real host registry, language list, default IME, or user files are modified. Product data directory remains `%APPDATA%\HagemiIME\Rime`, separate from original Weasel.
