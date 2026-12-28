# Terminal generation cleanup

This slice implements the existing journal model's explicit
`cleanup_ready` step. It is not a production installer entry and cannot
delete a journal, active payload, arbitrary directory or user data.

While holding the exclusive authenticated product lease, it checks the
exact current terminal record and independently authenticated previous and
incoming digests, obtains verified active/parked/staged evidence and a
trusted registration observation, and requires exactly the model's obsolete
parked previous or staged incoming generation. Both absent is already
done; partial, foreign, unknown or mismatched state refuses.

All non-obsolete slot proofs remain held. The obsolete generation's fully
verified immutable manifest is copied; only its own read handles are
released. Every expected directory and file is reopened with canonical
handle identity, trusted ACL, DELETE rights and no write/delete sharing.
All file hashes and the manifest hash are checked again using those same
handles, directory names and types are re-enumerated, and the exact current
journal and registration are rechecked. No deletion is attempted before
the entire delete-capable plan passes. Deletion uses handle disposition,
bottom-up and without recursive path deletion. The product lease and
protected ACL exclude legitimate concurrent writers; privileged external
mutation is outside this contract.

If any disposition or post-check is uncertain, return ambiguous and retain
the terminal journal. A partial generation no longer verifies and therefore
cannot be blindly retried; explicit recovery is required. No journal
rollover occurs in this component. A successful cleanup requires complete
post-state verification and the existing recovery model's done verdict.

Hosted Windows tests exercise committed/reverted cases for all three
operations, absent obsolete slot, invalid digest/record/registration,
unexpected file, alternate stream, partial inventory and locked member refusal, exact retained active contents
and terminal record, physical deletion and replay refusal. Additional cases
inject failure at the second disposition after the first real Win32 deletion
of a two-file obsolete generation; assert the remaining file and manifest
are preserved, journal and active unchanged, then reacquire the lease and
require manual recovery and refuse replay. Three further cases inject
unknown, foreign or throwing registration observations only after complete
physical deletion; require ambiguous, intact active and journal, done after
reliable observation and refused replay. The internal disposition seam is
used by the test; the public cleanup entry always uses Win32 disposition.
Registration observations are synthetic, no actual registration or user data access.
