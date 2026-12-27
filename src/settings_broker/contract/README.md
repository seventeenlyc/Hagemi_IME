# HAGEMI-IME-006-BROKER-CONTRACT (Configuration Authority & Generation Gate)

## Scope
Minimal executable PR-A slice from `HAGEMI-IME-005-WORKER-ARCH`: a pure in-memory,
dependency-free C++17 configuration authority snapshot and 5-tuple generation gate.

- **Directory boundary**: Only adds `src/settings_broker/contract/`. Does NOT touch
  root `CMakeLists.txt`, PR #2 files, other directories, or GitHub.
- **No external side effects**: Zero named pipes, zero credentials, zero network,
  zero device/OS settings, zero real input events. Bounded in-memory data structures only.

## Contract Summary
- **Authoritative snapshot**: `(broker_instance_id, config_generation, effective_enabled, available, expires_at_ms)`
- **Bound 5-tuple request ID**: `(broker_instance_id, config_generation, session_seq, revision, request_id)`
- **Fail-closed defaults**: Uninitialized, unavailable, expired, clock anomaly (0 or rollback),
  instance mismatch, same-generation conflict, out-of-order generation, or counter overflow
  immediately transition to `effective_enabled = false` and clear tracked state.
- **Explicit instance restart**: `begin_new_instance(new_instance_id)` invalidates all prior
  snapshots, issued requests, and pending candidates immediately. Instance IDs must be strictly increasing
  for the contract lifetime; historical identifiers cannot be reused.
- **Overflow protection**: Generation and request counters never wrap past `UINT64_MAX`;
  hitting the ceiling sets `overflow_halted_` and fails closed until an explicit new instance starts.
- **Latest request gate**: a newer session/revision or successful request supersedes old requests and
  candidates; stale session/revision attempts do not poison the current request. Duplicate candidate
  registration is rejected. Authority freshness is capped at 10 seconds and request TTL at 5 seconds;
  current_snapshot checks expiry and clock.
- **Publication identity**: the exact trusted publication is separate from effective runtime state. A conflicting same-generation publication is always rejected even after revocation/failure. Identical replay cannot reopen revoked/expired/faulted authority or extend the TTL; only a valid higher generation/new instance can recover.
- **Revocation**: `revoke_all()` simultaneously invalidates all issued requests and pending candidates.
- **Atomic one-time consume**: `verify_and_consume_candidate()` re-verifies clock, snapshot,
  expiry, full 5-tuple binding, and single-use flags under `std::mutex` before returning payload. Atomicity is limited to this in-memory contract; an
  actual TSF commit must perform its own final authoritative check.

## Files
- `CMakeLists.txt` — standalone CMake interface library + CTest executable.
- `broker_contract_types.hpp` — status enum, limits, `IMonotonicClock`, `AuthoritySnapshot`, `BoundRequestId`, `CandidatePayload`.
- `broker_authority_contract.hpp` — `BrokerAuthorityContract` implementation.
- `tests/test_broker_contract.cpp` — Release-safe (`REQUIRE`) unit tests covering all 8 required scenarios.
- `README.md` — this documentation.

## Build & Test (no CMake required)
```bash
g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -Werror -g -O0 \
  -Isrc/settings_broker/contract \
  src/settings_broker/contract/tests/test_broker_contract.cpp \
  -o test_broker_contract_debug && ./test_broker_contract_debug

g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -Werror -O2 -DNDEBUG \
  -Isrc/settings_broker/contract \
  src/settings_broker/contract/tests/test_broker_contract.cpp \
  -o test_broker_contract_release && ./test_broker_contract_release
```
