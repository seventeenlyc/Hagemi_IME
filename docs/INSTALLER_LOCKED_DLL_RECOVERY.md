# Hosted locked-DLL removal recovery

This slice addresses a repeat-uninstall failure after an authenticated
retired generation cannot be deleted. It does not implement cross-version
in-place upgrade or automatically kill a host process. It changes only
the hosted/owner trial transaction entry, not the production release gate.

- If an exact committed remove has its complete parked generation left
  intact and the registration observer proves absence, return cleanup
  pending (6). No terminal journal rewrite, new transaction, or readiness
  publication follows a refused cleanup.
- A subsequent fixed uninstall with the same embedded digest may perform
  one existing coordinator cleanup tick under the protected product lease.
  A refused intact cleanup remains pending; drift, missing members or
  an ambiguous partial deletion remain blocked (4); only exact cleaned
  terminal evidence permits success. No arbitrary directory or journal
  digest can authorize cleanup. New install refuses uncleared slots
  before extracting another source.
- Real hosted regression uses exact historical 85-member preview bytes,
  both Debug and Release. The fixture uses the independently reviewed #67
  historical staging tools (commit cab8592e4f32396aca1f99730639e66169f852ab68e42d33db115dbb21f0732d,
  actual CI run 52527613678), retaining the original immutable ZIP, manifest,
  source and all audit report checks. It does not relax the current default
  schema projection gate for newer payloads. An independent PowerShell process holds the
  actual installed x64 TSF DLL without delete sharing; verify safe
  refusal/reversion or pending, intact payload and original/user sentinels,
  then release and retry. Hosted-only injection holds the exact parked
  DLL at committed removal; repeated uninstall remains pending, attempted
  reinstall leaves no source, unknown inventory blocks, release and retry
  removes only the authenticated generation with unchanged terminal journal.
  The test-only injection is compiled out of trial entry builds.

This models a sharing conflict with a real DLL, not every Windows loaded
image/section-lock condition and not a physical desktop or reboot test.
Cross-version upgrade, signed distribution and actual user profile safety
remain separate. All tests run on disposable GitHub-hosted Windows.
