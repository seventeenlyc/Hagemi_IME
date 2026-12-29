# Targeted current-user TIP enablement contract

This slice connects the pure planner to a target-only native API, and exercises
that exact path using the existing disposable hosted standard-user fixture.
It is not a complete product first-run or a published installer.

* Preserve the full ordered language list and default input-method override.
* Verify fixed product registration in the ordinary-user context, plan using
  the existing validated planner, snapshot full metadata again immediately
  before invoking the fixed native API (only when one append is needed).
* Call only the fixed Hagemi profile using InstallLayoutOrTip and flags zero;
  the adapter has no configurable TIP, flags, or wholesale-list mutation.
* Verify bounded after-state readback and registration. If an unrelated
  metadata/default change occurs or the native result is unconfirmed, return a
  non-success state with the attempt marker; do not restore or replace a
  real user's list. The API does not provide atomic whole-list compare-and-append.
* The prior atomic conditional-append contract stays unchanged and is not
  claimed by this path.
* Only the disposable hosted test fixture may establish/restore its own
  synthetic language list as test setup/cleanup. It uses its existing exact
  temporary SID, Medium IL and fixed archive membership verification.
* The production ordinary-user launcher still needs to bind registration
  verification to the protected installed generation and integrate deploy,
  service readiness and first-run completion. Physical Win+Space, real
  interactive desktop and end-to-end installation remain unverified.

The pure regression checks no-op, missing/ambiguous language, preflight
change, native failure/unknown result, readback failure/timeout, metadata and
default changes, registration removal, delayed readback and idempotence.
The fixture exercises the same orchestration and native primitive with the
actual Windows API rather than a stub.
