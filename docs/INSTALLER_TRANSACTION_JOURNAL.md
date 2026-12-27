# Installer transaction journal (isolated development slice)

The journal does not install software. It is a fixed data contract for a future
elevated installer-owned transaction engine, separate from the existing
registration helper. The production registration mutation gate remains closed.

## Model

A record contains a 128-bit nonzero nonce, operation, direction, phase, completed
forward step count, and old/new generation digests. No stored filesystem path,
command, DLL name, user data, credential, or arbitrary operation is accepted.
The codec accepts only the exact versioned bounded line format; it is not a
cryptographic authentication format. Root ACLs and a product lock are mandatory
for future production use.

| Operation | Forward effects (only after persisting intent) |
| --- | --- |
| Fresh | publish verified staged generation; register incoming |
| Upgrade | unregister previous; park previous; publish incoming; register incoming |
| Remove | unregister previous; park previous |

A snapshot is four exact observed identities (active, parked, staged and
registration), each absent, previous, incoming, or foreign/unknown. The eventual
adapter must verify complete directory payload digest/ownership and the exact
dual-architecture/product registration state before assigning these identities.

For each step write-and-read-back intent before the side effect, verify readback
after it, then persist the completion record. On restart: exact before snapshot
allows re-execution or explicit clearing of an unapplied intent; exact after
snapshot allows recording completion without repeating the side effect. Anything
else, including partial or foreign state, stops for explicit recovery. Rollback
is a recorded direction and reverses only the known completed prefix in reverse
order. Committed/reverted terminal records never restart earlier mutations.
A later cleanup implementation may only remove exact verified parked/staged
product generations; never user dictionaries/settings.

## Windows record store

The Windows-only store operates in an existing exclusive, caller-owned local
folder with fixed names journal.v1 and journal.v1.tmp. It rejects non-local
roots, ambiguous Win32 components (including trailing dots/spaces and device names), non-canonical directory handle paths and identity changes, ancestor reparse points, linked/invalid record, stale
temp, unexpected prior record, illegal successor and partial writes. It creates
temp with CREATE_NEW, writes bounded bytes, calls FlushFileBuffers and closes,
rechecks both records, uses same-directory MoveFileExW WRITE_THROUGH, then
reads back exact next record. A missing or stranded temporary file after a
failure may need explicit recovery; no deletion or blind retry is performed.
This is a process-restart protocol, not demonstrated sudden-power-loss
durability. Non-cooperating external writers are outside this exclusive-root
contract. Production needs actual protected ACL and verified transaction lock,
generation digests, registry/FS adapter, and crash recovery tests.

The actual store smoke runs only in the project's hosted Windows runner, in a
unique RUNNER_TEMP folder, using synthetic records and sentinel files. It never
touches Program Files, TSF, registry, personal data, or production installation.
Linux and Windows run the model in Debug and Release, including full forward
and reverse histories, crash-window before/after ambiguity, foreign snapshots,
strict codec and illegal successor tests. The Windows store additionally checks
real byte publication, restart readback, stale temp, corrupt journal and refusal.
