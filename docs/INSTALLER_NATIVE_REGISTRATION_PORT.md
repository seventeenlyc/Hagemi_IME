# Leased native registration port (isolated preview only)

This slice connects the existing real Windows registration backend to the
lease-bound generation coordinator. The caller supplies independently trusted
previous/incoming manifest digests and owns the protected session; the port
retains no borrowed lease or generation references. Its product registration
mutex remains held throughout the transaction, on a single thread. The active
proof must still hold the exact canonical active directory, must match a
trusted manifest digest, and must contain both fixed product TSF DLL paths.
A moved-from proof or lease conveys no authority. Observations read actual
registry ownership even before the active directory exists. Partial or
unrestored registration effects remain blocked rather than silently replayed.

The one-off hosted Windows fixture uses the fixed previously audited 85-file
preview generation, including the two product DLL filename mappings. It checks
wrong slot/digest, moved-from proof/lease, non-recursive same-thread and cross-thread mutex exclusion, real
paired registration through the persisted coordinator, controlled second-view
failure and compensation, explicit rollback, terminal cleanup and no replay. An isolated fixture reports an uncertain result
only after actual successful compensation, verifies the port remains poisoned
with its original intent intact, and never leaves real registry leftovers.
It runs Debug and Release with COM initialized in the same thread. Fixture
failure injection is not enabled in a production build.

No production entry point, Program Files mutation, installation, cloud calls,
public Release, or user-computer work is introduced here. This is not an
installable package or corresponding-source completeness claim. A future
installer entry must provide the fixed protected location, independently
authenticated release input, and complete transaction and lifecycle handling.
