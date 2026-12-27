# Protected installer root prerequisite (isolated Windows)

The read-only `ProtectedRoot` guard accepts an existing absolute fixed-drive root
with an Administrators/SYSTEM owner and a present, non-null, protected DACL. It
rejects unsupported ACE forms and any allow ACE granting an untrusted SID rights
outside the explicit read/execute set, including inheritance-only grants.
Deny ACEs are not used to excuse broad allow ACEs. It also checks nested payload
directory/file ACLs and trusted ownership; root DACL protection is required.

Every traversed directory is opened with reparse-point semantics and its actual
DOS handle name checked against the expected lexical path. The guard retains the
directory handles without delete sharing. Payload handles require a regular
disk file, one hard link and protected ownership/permissions, and are retained
without write/delete sharing. A borrowed payload handle can be used for later
byte hashing; it does not authenticate the content. Paths are not reopened for
the immediate read. Root location authorization and full payload hash binding
are intentionally not part of this standalone contract.

The isolated hosted Windows tests create their own synthetic roots under
RUNNER_TEMP with explicit SDDL. They check protected and broad-writer ACLs,
inherit-only untrusted writers, unprotected DACL, ordinary owner, loose payload
ACL, hard links, lexical aliases, actual junction ancestor, and denied write and
rename operations while a payload/ancestor is held. The external junction target
sentinel must remain unchanged. Debug and Release both run the same assertions;
no fixture is copied into a production binary or installer.

## Not enabled in production

This guard neither sets ACLs nor registers, loads, launches, installs, upgrades
or removes production data. The caller must independently prove the fixed
product location, installer-owned ACL creation and persistent product lock,
authenticate the exact payload bytes, maintain this guard throughout the sensitive
operation, and integrate the reviewed transaction journal/recovery strategy.
Privileged administrators and SYSTEM remain trusted; this is not isolation
against a hostile privileged actor or a guarantee that ACLs cannot change.
Actual Windows CI is required. No user-PC operations or public release.

