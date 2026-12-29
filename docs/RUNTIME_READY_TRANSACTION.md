# Runtime-ready transaction integration candidate

The existing installer coordinator holds the exclusive privileged product lease.
The readiness marker is invalidated after exact initial image verification and
before staging/rollover; a held marker or malformed/foreign marker prevents
the journal transition. Persist/effect/cleanup refuse a present or unknown
readiness marker, so an accidental direct coordinator call cannot bypass the
gate. After a durable terminal record, clean generation/registration readback
and source cleanup, the existing setup entry publishes the matching readiness
projection or checks its absence when nothing is installed. Rollback can
restore only the independently verified previous image. No private journal
or lock ACL is weakened.

A matching marker with an administrator-only ACL is not ready: explicit
System/admin full and Builtin Users read-only ACEs are checked exactly.
The ordinary hosted trial verifier additionally holds the protected marker
and authenticates the complete active generation before checking the
already-owned runtime. No caller-controlled root, actual cloud capability,
or new start-up behavior is added.

The owned hosted trial test checks the real installed marker against its
committed digest, the direct privileged removal refusal while a reader holds
the marker (journal and marker unchanged), same-image idempotence, and marker
absence after uninstall. The fixture still uses the historical exact 85-file
payload and does not establish production first-run, actual standard account
read/write policy, physical Win+Space, or interactive GUI acceptance.
