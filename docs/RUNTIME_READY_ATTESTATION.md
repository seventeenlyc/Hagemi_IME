# Runtime-ready projection (candidate contract)

The installer journal and root lease remain administrator/SYSTEM-only. An
ordinary first-run entry cannot authenticate its own generation by embedding
a digest of itself. Instead, the installer projects the independently verified
terminal active-generation digest into a separate protected file, outside
the active generation. The marker is not the journal or a new install authority.

## Machine transaction boundary

- After durable terminal commit/reversion and actual independent full digest
  readback, only a fully cleaned state with exact active/registration digest
  agreement can publish a marker; absent active requires absent marker.
- Before any new installer transaction effect, invalidate the matching marker
  under the Existing privileged lease. An occupied or untrusted marker blocks
  effects; never treat an unreadable marker as absent.
- A fixed temporary filename, explicit protected administrator/SYSTEM-write
  and users-read ACL, exclusive handle, flush/readback, and atomic no-replace
  rename make publication bounded. Stale temporary files block rather than
  being silently cleaned.
- Reverted upgrade/remove can project the correctly restored previous digest,
  never a failed incoming payload. Removed or rolled-back fresh generation has
  no marker.
- Do not weaken machine registration observer, private journal ACL or lock
  permissions. The transaction coordinator still needs to wire the store
  before effects and after cleanup, with the same exclusive lease and verified
  observations. The current protected producer is not yet called.

## Ordinary runtime boundary

The read-only guard uses OS-selected x64 Program Files, exact protected root,
the current non-elevated Medium IL token, a held ordinary-readable marker
with explicit protected ACL and a strict canonical record, then verifies
the complete active generation against its digest. Marker and generation
handles deny write/delete sharing: installer invalidation must fail before
mutation while an ordinary guard is active. This does not grant the ordinary
process a privileged installer lease. Separate read-only registration
verification still must reject all current-user COM shadows and validate
machine paths, then ordinary seed/deploy/TIP/service operations can proceed.

The pure unit tests exercise terminal states, cleanup/foreign/unknown
rejection, canonical encoding, generation comparison, and pre-effect
invalidation decisions. Native Windows store/guard, actual ordinary-user
ACL access, refusal while the held marker is busy, crash recovery and
integration with the existing transaction are not yet validated. No
installer or public release is produced from this code alone.
