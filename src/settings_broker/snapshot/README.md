# HAGEMI-IME-009: offline settings-to-authority bridge

The bridge owns one actual `ControlSession` and one actual
`BrokerAuthorityContract`, using the existing settings store and credential-status
interface without another parser or credential value read. It exposes no mutable
contract/control reference and no production API accepting a detached snapshot.

- Construct with a store, credential-status query, monotonic clock and a valid
  authority TTL (1 to the contract maximum; invalid input stays OFF).
- Default OFF. `begin_service_instance(full_token)` binds a new 32-character
  lowercase hex token and never truncates or hashes it into an identity. The
  local numeric ID is strictly increasing for this coordinator lifetime.
  Historical tokens are retained in a bounded fixed table; exhaustion or
  counter overflow latches OFF. A separate process must generate fresh
  tokens; history is not persisted across coordinator lifetimes.
- Only `reload(current_token)` may read and publish a fresh control snapshot.
  A delayed call carrying a prior token is rejected. The control generation
  watermark survives token rotation within this owner; cached generations
  cannot renew a revoked or expired authority. Every successful fresh reload,
  even unchanged settings, advances the contract generation, invalidating all
  previous issued requests and candidates. The exact clock snapshot is
  observed once per view, avoiding a torn expiry-boundary display.
- Only validated, successful, non-fallback settings with enabled AI,
  MockLocal, no cloud calls, and all unimplemented permissions (context,
  voice, live, screen, document) OFF may enable authority. Malformed/inconsistent
  settings, load failure, expiry, clock anomaly, overflow, and conflicts make
  the bridge authority unavailable, invalidate tracked requests and show no
  active TTL; a trusted explicit local revoke only disables a valid authority
  and does not write user settings. Failed publications and reversible revoke
  preserve their own status on identical replay; re-enabling requires a fresh
  explicitly enabled reload, never a cached replay. The bridge overlays its
  publication availability on the owned in-memory contract, whose revoke
  method alone does not mark availability false.
- Request registration, candidate verification and one-time consumption are
  serialized. Stale service tokens are rejected without modifying current
  authorization. A C++ friend explicitly gated to the test target probes
  otherwise-unreachable states; the production header has no friend access. This is a trusted in-process contract, not an
  authenticated IPC connection or guarantee about a future OS commit.

## Offline tests

`cmake -S src/settings_broker/snapshot -B build-snapshot -DCMAKE_BUILD_TYPE=Release`
then `cmake --build build-snapshot --config Release` and
`ctest --test-dir build-snapshot -C Release --output-on-failure`.

Or from repository root:
```bash
g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -Werror -O2 -DNDEBUG \
  -DHAGEMI_BROKER_SNAPSHOT_ENABLE_TEST_ACCESS=1 -Isrc -Isrc/settings_broker/snapshot \
  src/settings_broker/snapshot/tests/test_broker_snapshot.cpp -o test_snapshot
./test_snapshot
```

Tests include real store reloads, malformed and disabled settings, non-mock
providers, explicit cloud/unused permission denial, availability on failed
loads/conflicts/overflow, disabled/error/revoked replay status, expiry and clock
anomaly, old binding and old generation rejection, token-history capacity,
invalid TTLs, record consistency at the expiry boundary, two concurrently
released candidate consumers and parallel readers.
Temporary directories are uniquely created and only those owned by the test
are removed. No network, named pipes, actual devices, user credentials, or
actual input are involved. Production broker/TSF integration is a later PR.
