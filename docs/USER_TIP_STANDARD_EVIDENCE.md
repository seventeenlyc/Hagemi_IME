# Hosted standard-user TIP probe (not production setup)

The existing administrator-run evidence established a real target-only Windows
`InstallLayoutOrTip` append. This independent probe addresses one remaining
gap: a real fresh standard, non-administrator user, not a filtered admin token.
It **does not** exercise an interactive desktop, Win+Space or full first-run.

Only the hosted Windows job for this repository may run the parent fixture.
The parent verifies the same pinned archive and every manifest member, registers
only Hagemi's two exact preview DLLs, creates a uniquely named temporary local
standard account, copies the specific test files into a protected ProgramData
fixture, and launches a one-shot limited S4U scheduled task. S4U is noninteractive
and stores no password; the generated account password is never printed or used
as a task credential. The child verifies the exact SID, no Administrators group,
actual Medium integrity SID, loaded user profile, actual dual registration,
single target-only append, preserved complete language/default metadata,
idempotence, and restoration. The parent requires exit 0 and a final success
marker; timeout or unsupported profile/session behavior fails rather than being
reported as success. The parent stops and unregisters its exact task, restores
the original administrator list before unregistering, checks actual final product
registry absence, removes only its exact synthetic SID/profile and fixture root.
No production code or user host is changed.

References:
- [InstallLayoutOrTip](https://learn.microsoft.com/en-us/windows/win32/tsf/installlayoutortip)
- [TASK_LOGON_TYPE / S4U](https://learn.microsoft.com/en-us/windows/win32/api/taskschd/ne-taskschd-task_logon_type)
- [New-ScheduledTaskPrincipal](https://learn.microsoft.com/en-us/powershell/module/scheduledtasks/new-scheduledtaskprincipal)

A noninteractive standard account result is distinct from physical keyboard focus,
interactive TSF behavior, actual installer registration, and complete first-run.
