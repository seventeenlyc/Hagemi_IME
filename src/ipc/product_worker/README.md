# Product Worker protected bootstrap

The ordinary production `hagemi_worker` now has a separate
`--native-worker-channel <pipe> <inherited-handle>` entry on Windows. The
existing no-argument offline mock protocol and independently built fixture
are unchanged. The native entry does not accept an installation path, SID,
session, settings root or PID from the caller. Only the x64 ordinary,
non-elevated interactive product server can offer a controller channel.

Both sides independently derive Program Files from the OS, recognize only
`HagemiIME/x64` (MSI layout) or `HagemiIME/active/x64` (legacy generation),
hold canonical non-reparse directories and the fixed
`WeaselServer.exe` / `hagemi_worker.exe` image handles, reject nonprotected
ACLs and hard links, and verify their own process image, SID and session.
Product paths require administrator/SYSTEM ownership and no write grant to
untrusted SIDs; inherited read-only ACLs are permitted. This assumes privileged
installers/administrators and the verified server process are trusted; process
injection or hostile privileged replacement is not covered. No assertion is
made that a particular installed MSI currently satisfies that ACL requirement.

The server-side launcher uses its own least-rights, inheritable process handle,
an explicit handle inheritance list, suspended process creation with atomic
Windows 10+ job-list assignment, an owned kill-on-close job, readback of job membership, exact child-image validation and the authenticated pipe from
the preceding slice. The child accepts only that handle after checking the
fixed server identity and actual pipe endpoint; it does not open a PID received
from an unverified caller. The worker's closed, versioned protocol accepts
only status, revoke and stop from the controller. There is no suggestion or
settings/credential operation in this slice. The real provider gate is OFF;
even a valid controller cannot enable it. No new backend links to WinHTTP,
actual credentials or cloud providers. The current mock preview is unchanged.

The isolated Windows runner compiles the actual production Worker and a
test-only server harness; a disposable standard user exercises both fixed
layouts, exact copied binary hashes, untrusted filename outside the root,
invalid parent handle, a user-writable image ACL fault and actual protected
cross-process OFF/revoke/stop/relaunch, abrupt host exit with independent contained process-tree cleanup. No claim that outer cleanup alone proves the inner job independently. No installer, registration, real
desktop or real user record is used. The synthetic server harness is not
shipped. The server-side launcher is ready for an explicit backend call site;
the actual upstream WeaselServer does not yet instantiate it. Do not claim
end-to-end native product input or real provider readiness until the call
site and role-bound suggestion protocol have separately passed review and CI.
