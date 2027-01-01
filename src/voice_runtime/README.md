# HAGEMI-IME-004-VOICE-RUNTIME (Synthetic Offline ASR Coordinator)

## Scope
Minimal, synthetic offline ASR session coordinator built strictly on top of
`hagemi::voice_session::VoiceSessionModel` (reuses its validation and exact-handle
session check/conditional stop; no duplicate consent model).

- **No real hardware or network**: zero microphone access, zero real ASR/LLM API calls,
  zero credentials, zero OS/IME input-event injection.
- **Candidate-only**: `direct_commit_allowed` is always `false`. Only the **single latest**
  ASR candidate is retained, displayed, and authorized for explicit user selection.
- **Re-verification**: Display (`current_candidates()`) and explicit selection
  (`verify_and_select_candidate()`) validate the active ASR handle (`kind`, `instance_id`,
  `session_seq`, `result_seq`), full text, expiry, single-use selection, and
  `model_.candidate_is_current()` (required public API of `VoiceSessionModel`). Stale, non-ASR,
  and double-consumed candidates are rejected with empty output.
- **Full-handle pre-check**: `ingest_external_virtual_result()` checks `kind`, `instance_id`,
  `session_seq`, and `session_label` before calling `model_`, rejecting Live/old-instance/
  old-session/mismatched-label results without disturbing `last_result_seq_`.
- **Resource safety & fault cleanup**:
  - If `open()` returns `false` or throws after allocating partial resources, every service
    whose `open()` was **attempted** receives an idempotent `close()`. Services that were
    **not attempted** are never closed.
  - `SourceExhausted` closes capture and transcriber resources immediately while allowing
    the last still-valid candidate to be explicitly selected within its original expiry window.
    Late results after EOF are rejected; repeated `pump_one_frame()` / `stop()` calls do not repeat `close()`.
  - Any expiry, revocation, or result-limit termination cleans up resources promptly, including expiry detected at query time or during opening a service. Result sequence is an identity, not a count; the model enforces the true frame/result budgets.
- **Lifecycle & Threading Assumptions**:
  - Single-coordinator / trusted-host in-memory model ONLY (not a cross-process credential).
  - Input source and transcriber callbacks must NOT re-enter the coordinator.
  - An inactive coordinator (or one that does not own an active ASR session) never calls
    `model_.stop_session()` on `stop()` or destruction, so it cannot revoke another pending
    confirmation token.
  - Plain text input (`handle_plain_text_input()`) never invokes voice callbacks.

## Files
- `CMakeLists.txt` — standalone CMake build targeting C++17 (uses `voice_session` model headers).
- `voice_runtime_types.hpp` — runtime status enum, limits, synthetic PCM16 chunk, source/transcriber interfaces.
- `voice_runtime_coordinator.hpp` — `AsrVoiceRuntimeCoordinator` implementation.
- `synthetic_fixture.hpp` — in-memory synthetic PCM16 source & fake virtual transcriber with fault-injection flags.
- `examples/voice_runtime_fixture.cpp` — standalone synthetic simulation fixture binary.
- `tests/test_voice_runtime.cpp` — Debug/Release-safe (`REQUIRE`) unit & regression tests,
  including deterministic blocked-open/read/feed/close gates, stale-handle stop,
  unchanged candidate on rejected duplicate start, clock expiry during candidate
  reverification and EOF, and no late results after cancellation/replacement.

## Isolated Build & Test (no CMake required)
```bash
g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -g -O0 \
  -Isrc -Isrc/voice_session -Isrc/voice_runtime \
  src/voice_runtime/tests/test_voice_runtime.cpp -o test_voice_runtime_debug && ./test_voice_runtime_debug

g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -O2 -DNDEBUG \
  -Isrc -Isrc/voice_session -Isrc/voice_runtime \
  src/voice_runtime/tests/test_voice_runtime.cpp -o test_voice_runtime_release && ./test_voice_runtime_release
```
### Isolated read-only settings source

`OfflineVoiceSettingsSource` owns a distinct settings-bound voice model and
a lazy `settings_control::ControlSession` over the caller's **private test**
`AppSettingsStore`. The caller keeps its store and clock alive; finish all
borrowed model/runtime calls before destroying the owner. The owner alone
publishes settings. It does not discover a real user path, write settings,
query credentials, open hardware or send network traffic. Initial state is
OFF, even with valid bytes on disk. Explicit reload revokes the prior
publication before reading, uses the actual ControlSession generation and
the model's unique source identity, and starts its bounded TTL before I/O.
A shared checked clock fails the owner closed on rollback/zero. The synthetic
ASR coordinator forwards the trusted model ID at its existing confirmation
gate (legacy callers can omit it). No production IPC or authentication claim.
