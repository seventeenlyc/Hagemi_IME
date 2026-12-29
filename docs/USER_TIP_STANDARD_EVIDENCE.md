# Hosted standard-user TIP probe (not production setup)

The existing administrator-run evidence established a real target-only Windows
`InstallLayoutOrTip` append. This independent probe addresses a real fresh
standard, non-administrator user, not a filtered admin token. It **does not**
exercise physical Win+Space or full interactive first-run.

Only the hosted Windows job for this repository may run the parent fixture.
The initial S4U scheduled-task route failed with access denied on both disposable
Windows runners. The new probe uses Microsoft's supported
`CreateProcessWithLogonW` with an ephemeral generated local account, profile
loading, suspended startup, and no console window. It does not alter the
existing desktop or task ACL, local security policy or privileges in response
to failure. It supplies a null environment block so the child receives its own
user-profile environment, not the runner's credentials. The synthetic password
exists in memory only, is cleared after launch and the exact account is deleted
afterward. No password or real credentials are placed in arguments or logs.

The parent checks the child's actual token before resume: exact SID, absence of
Administrators group, exact Medium integrity SID. The child independently checks
these again and binds its profile directory to the exact SID's profile registry
entry. The parent verifies the same pinned preview archive and members and
registers only the two exact preview DLLs. The child verifies registration,
target-only append, complete language/default metadata, idempotence, and
restoration. The parent requires process exit 0 and a final success marker,
checks bounded evidence file shape, restores its own language list and
registration, and removes only the owned synthetic SID/profile and controlled
root. Arbitrary user-writable output contents or links fail cleanup without
privileged traversal. Unsupported environment or nonzero exit fails the probe.

References:
- [InstallLayoutOrTip](https://learn.microsoft.com/en-us/windows/win32/tsf/installlayoutortip)
- [CreateProcessWithLogonW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createprocesswithlogonw)
- [TASK_LOGON_TYPE / S4U](https://learn.microsoft.com/en-us/windows/win32/api/taskschd/ne-taskschd-task_logon_type)

A standard-account noninteractive probe is distinct from physical keyboard focus,
interactive TSF behavior, actual installer registration, and complete first-run.
