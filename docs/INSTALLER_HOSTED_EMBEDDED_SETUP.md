# Hosted-only embedded native setup test

The host test is a native PE executable with the 85 fixed preview payload
members and the independently pinned manifest embedded as resource bytes.
This avoids running a second elevated executable from a user-writable
temporary directory. The packaging input remains the independently audited
preview ZIP and explicitly verified registration-layout generation.

The executable is built with a hosted-only compile guard, AMD64 and elevated
administrator checks, and a fixed CLI (verify payload, install, uninstall).
No custom destination, source path, product ID, manifest digest, or arbitrary
command is accepted. It validates all embedded resource sizes/hashes before
acting, creates a fresh protected nonce-named source under the canonical
OS Program Files parent, and uses the existing native registration gate,
session lease, staging import and persisted coordinator for actual fresh
registration or removal. Terminal rollover is explicit. On a failed new
transaction it requests rollback only when the exact current transaction
can be reconciled; ambiguous observations retain state. Successful source
cleanup preflights held DELETE handles for the exact inventory, rehashes
via those handles and disposes only those objects. A sharing conflict or
unknown member preserves evidence and returns cleanup-pending; a retry
uses only the durable transaction nonce and never scans/deletes wildcard paths.

The disposable Windows workflow compiles and executes Debug and Release,
directly checks installed 85/85 bytes, actual COM/TIP machine views and
absence of current-user shadows, all five language profiles, idempotence,
actual source cleanup refusal/retry and unknown-member preservation, remove/reinstall, and
preservation of synthetic original Weasel and user data sentinels. It
retains the tiny stable lease/journal metadata across uninstall to permit
a verified next transaction. The test does not start the runtime, install
on a user's computer, or publish an executable as a Release asset.

This is a **hosted verification tool, not a user-ready setup**. Ordinary-user
deployment/service start, real desktop input and original Weasel coexistence,
a distinct-version upgrade, package signing and corresponding-source
completion are separate acceptance gates. A future public or user test
delivery needs explicit approval. If a thin NSIS shell is subsequently
added, it must not execute an elevated helper from ordinary-user-writable
TEMP.
