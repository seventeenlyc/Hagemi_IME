# Installer operation lease (prerequisite only)

The fixed preprovisioned hagemi-install.lock file resides in the stable
protected product container. Installer generation directories reside beneath
that container and can change; never rename/delete the container or the lock
while any installer is operating. No create, repair or removal of the lock is
performed by this contract. Existing roots are checked by ProtectedRoot;
the opened lock handle is checked for canonical location, ACL/owner, no links
and no write/delete sharing. A single byte is locked exclusively without
waiting; empty lock files are valid. Contention or any verification error
returns unavailable. Lock ownership must span the full transaction including
journal recovery. Lock release on process exit does not imply successful
recovery; a new owner must read and reconcile the persisted journal. The
root and lock handles remain held across moves of the RAII lease.

The eventual privileged product-root provisioner must create an administrator/
SYSTEM-only lock ACL in a protected container and validate the fixed product
identity. If another principal has read access it may deny service by holding a
lock, not obtain authorization; do not bypass lock failure. This does not
authenticate payload bytes, authorize registry writes, replace production
registration guards, or grant rights to modify user dictionaries. No product
install, upgrade, removal or real system changes in this slice.
