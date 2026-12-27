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
  MockLocal and no cloud calls may enable authority. Malformed/inconsistent
  settings, load failure, expiry, explicit revocation and overflow close it;
  a trusted local revoke is immediate and does not write user settings.
  Re-enabling after a reversible revoke requires a fresh explicitly enabled
  reload, not a cached replay.
- Request registration, candidate verification and one-time consumption are
  serialized. Stale service tokens are rejected without modifying current
  authorization. A fixture-only C++ friend probes counter states; it is not
  a production input method. This is a trusted in-process contract, not an
  authenticated IPC connection or guarantee about a future OS commit.

## Offline tests

`cmake -S src/settings_broker/snapshot -B build-snapshot -DCMAKE_BUILD_TYPE=Release`
then `cmake --build build-snapshot --config Release` and
`ctest --test-dir build-snapshot -C Release --output-on-failure`.

Or from repository root:
```bash
g++ -std=c++17 -pthread -Wall -Wextra -Wpedantic -Werror -O2 -DNDEBUG \
  -Isrc -Isrc/settings_broker/snapshot \
  src/settings_broker/snapshot/tests/test_broker_snapshot.cpp -o test_snapshot
./test_snapshot
```

Tests include real store reloads, malformed and disabled settings, non-mock
providers, expiry and identical replay, old binding and old generation
rejection, token-history capacity, invalid TTLs, record consistency at the
expiry boundary, two concurrent candidate consumers and parallel readers.
Temporary directories are uniquely created and only those owned by the test
are removed. No network, named pipes, actual devices, user credentials, or
actual input are involved. Production broker/TSF integration is a later PR.
