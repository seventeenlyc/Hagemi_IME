# Installer registration transaction (development slice)

This is an isolated registration foundation, not a production installer. It
never installs an IME on a developer's machine and the normal production
helper currently declines mutation until installer ACL, payload verification
and the install transaction/journal are integrated.

- The reusable registration transaction accepts only a wholly absent
  product or a wholly owned, verified pair. Partial or foreign states are
  refused. Fresh installation is x64 then x86; removal is reversed.
  The helper serializes cooperating transactions with a product-specific
  global mutex; a busy or abandoned lock rejects mutation. Every step
  checks the whole expected snapshot. Compensation is limited to views
  actually attempted, including potentially partial failures. Changes
  before the first write refuse with zero actions; unexpected later
  drift and failed rollback are explicit, not success.
- The Windows x64 helper targets only the Hagemi product GUID and compares
  exact machine COM registry paths in explicit 64/32-bit views. The helper
  refuses current-user COM/TIP shadow registrations, unexpected TIP
  language/profile subkeys, a TIP tree visible in only one explicit machine
  registry view, unknown registry state, DLL
  path/architecture mismatch and reparse paths. It invokes only the Windows
  system regsvr32 with explicit arguments and bounded wait; timeout poisons
  the operation rather than retrying blindly.
- Normal helper is built separately and expects the installed product name
  and fixed Program Files root; it is not packaged by the current preview
  whitelist. The test-only binary is enabled only by the hosted fixture
  build option, runs under the existing GitHub hosted guard in a unique
  runner temporary directory, and uses renamed actual compiled DLLs. It
  verifies absence, controlled second-view failure and rollback, paired
  register/unregister, idempotence, exact product profile/COM readback, and
  no residual registration. Every profile snapshot logs both explicit machine
  view visibility results in the fixture. Both views must be absent or both
  present with the exact five-language structure (including after the first
  registration step); a shared Windows registry path need not be physically
  duplicated, but both readbacks must agree. Failure leaves ambiguous state on the disposable
  runner for diagnosis; raw emergency unregister calls are prohibited.
  Never run the fixture on a personal machine.
- The pure transaction tests run independently and use checked conditions
  even in optimized builds.

Not covered here: installation-directory ACL/payload ownership verification,
transactional filesystem upgrade, user data/settings, service/autostart,
crash-persistent recovery journal, complete arbitrary TIP metadata ownership,
non-cooperating registry writers, real installed upstream coexistence,
signed setup executable, or actual desktop typing under a formal installer.
A clean hosted fixture is not a production release.
