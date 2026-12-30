# Actual isolated Rime dictionary baseline (HAGEMI-IME-093)

This is a measurement-only test for the exact existing Luna Pinyin runtime,
not a new dictionary, installer, or physical keyboard acceptance.

- Schema: `luna_pinyin` from locked `rime/rime-luna-pinyin@f37b542c8cc41e79682e5e3040154ce6e3f17ff8`, using preset vocabulary.
- Fixed synthetic evaluation: 45 phrases across legacy, modern and polyphone strata.
- Foundation CI builds the probe on GitHub-hosted Windows with the **same** native
  build's pinned Rime header/import library, x64 DLL and verified 68 static data files.
  The read-only data inventory must match the staged fixture byte-for-byte.
- Dedicated temporary fixture root; rejects links and existing user directory.
  No real user profile, network service, or registry access. The test sets a
  ten-candidate page and simplified Chinese, disables user dictionary learning
  in a fresh profile, never selects or commits a candidate, and uses a fresh
  session per case.
- Actual composition and menu are checked before candidate enumeration.
  Rank 0 denotes expected word absent from the successfully enumerated first
  ten candidates; invalid API results, empty menus, or incomplete iteration
  are failures, not misses.
- The report records commit, DLL and data report SHA-256, case SHA-256,
  cold deployment milliseconds, generated fixture bytes (excluding seed),
  and per-stratum Top1/Top10 counts. These are single-run measurements, not
  latency percentiles or claims of real-world typing quality.
- The two small evidence files are uploaded as CI artifacts only. No test exe,
  fixture profile, or actual user input is shipped. No additional corpus is included.

The actual hosted results must be read from CI; offline report-schema tests
alone do not establish actual coverage or deployment performance.
