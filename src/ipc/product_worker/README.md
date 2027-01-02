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
status, revoke and stop from the controller, plus the later explicit read-only
settings intent query described below. There is no suggestion or credential operation. The real provider gate is OFF;
even a valid controller cannot enable it. No new backend links to WinHTTP,
actual credentials or cloud providers. The current mock preview is unchanged.

The isolated Windows runner compiles the actual production Worker and a
test-only server harness; a disposable standard user exercises both fixed
layouts, exact copied binary hashes, untrusted filename outside the root,
invalid parent handle, a user-writable image ACL fault and actual protected
cross-process OFF/revoke/stop/relaunch, abrupt host exit with independent contained process-tree cleanup. No claim that outer cleanup alone proves the inner job independently. No installer, registration, real
desktop or real user record is used. The synthetic server harness is not
shipped.

The upstream production `WeaselServer.exe` also exposes a zero-input,
one-shot backend status command: `--hagemi-ai-worker-status`. It runs before
ordinary startup, on the explicitly launched process only (not in an IME
callback, tray, or existing service). It connects to the fixed protected
production Worker, verifies OFF, revokes, and verifies clean stop. It returns
0 on that exact OFF-only roundtrip; 5 on launch refusal; 31 on protocol or
cleanup failure; 87 on malformed/mixed arguments; 50 for unsupported
non-x64 builds. This command remains independent of ordinary server startup and TSF/UI.
There is no settings lookup, prompt, microphone, network, credential access,
normal IPC endpoint, Rime initialization, or persistent user state in this
command. It cannot enable the provider or change an existing service.

Foundation's native hosted build separately copies its real upstream
`WeaselServer.exe`, exact production Worker (not the renamed provider
fixture), and its explicit native DLL dependencies under the same two
protected disposable layouts. It tests status/revoke/stop and repeated
invocations, quoted exact argument handling, malformed/mixed command refusal,
outside-root and writable-Worker refusal, and absence of new Hagemi/Rime
profile directories. No installed MSI or existing desktop is changed.
This is a backend diagnostic integration, not yet a suggestion request
route from the real long-running server; no end-to-end typing or model
provider readiness is established.

## Backend OFF-only owner

ProductWorkerBackend owns the actual protected connection on a single joined
backend thread. No caller performs pipe/process I/O. It publishes only last
observed OFF proof counts and bounded coalesced revoke acknowledgments, sends
a nominal 500 ms status heartbeat to maintain the five-second idle channel,
and revokes/stops on shutdown. A launch/exchange/cleanup failure is terminal;
there is no auto-restart or new command/permission. The protected standard
account harness proves the Worker remains connected beyond its idle timeout,
acknowledges a queued revoke and shuts down cleanly. At that stage no normal server startup, TSF, UI, credentials, input or provider call site was connected.
The owner must not wait for destruction/join on the UI or key callback path.

## Actual upstream one-shot probe uses the backend owner

The existing --hagemi-ai-worker-status zero-input command now waits for the
protected backend's initial and subsequent OFF heartbeat, queues a revoke,
verifies its acknowledged sequence and requests orderly shutdown. It remains
an explicitly invoked diagnostic before ordinary IME initialization, not a
normal server startup or a key callback. The prior exit contract is retained:
launch refusal is access denied (5); timeout/protocol/cleanup failures are
general failure (31); success requires acknowledged revoke and clean stop.
The standard-account harness also checks consecutive accepted revoke
sequences followed immediately by shutdown, and terminal fault/zero proof
when a backend cannot launch under an untrusted path.

## Explicit read-only AI settings intent
The protected controller may explicitly query SETTINGS_INTENT. The Worker
resolves the current user OS LocalAppData default known folder and holds
canonical non-reparse directories to fixed HagemiIME/settings/settings.cfg;
it reads only through AppSettingsStore. Missing/unreadable/invalid is
INTENT_UNAVAILABLE; valid master OFF is INTENT_DISABLED; valid master ON is
INTENT_REQUESTED. These are intent observations, not live capabilities:
ordinary STATUS remains OFF regardless; no credentials, network, user input,
writes, path arguments, automatic polling, generation authority or real UI
integration. This path is distinct from Rime data and the settings center's
other configuration. The protected standard-account harness uses only a
disposable isolated profile and explicitly creates, checks byte-identical
readback, and removes its synthetic settings fixture. The existing zero-input native status probe never queries it. The later normal lifecycle independently reads the same nonsecret intent.
The same synthetic fixture checks a second hardlink is rejected and removes
only that owned link before checking the original file remains unchanged.

The Worker-specific directory guard requests FILE_LIST_DIRECTORY plus
FILE_READ_ATTRIBUTES and omits delete sharing on every held canonical
ancestor. The existing shared installer helper is unchanged. Hosted ordinary
account checks root and ancestor rename denied while held, successful moves
once released, then an actual junction ancestor targeting the valid synthetic
profile is refused. Only the owned junction is removed before restoring and
checking the original bytes. The helper does not claim hostile same-user
isolation.

## Explicit asynchronous intent observation
ProductWorkerBackend exposes a nonblocking, controller-owned refresh ticket.
The single joined thread performs the protected query and OFF heartbeat.
Only the latest ticket can expose the enum, for at most 2000 ms measured from
before I/O, never renewed by a heartbeat. Replacement, revoke, stop and
fault invalidate observations; no automatic query through the Worker, provider authority or settings write is added by this ticket interface. A cached value records intent at
the read, not a current permission, and can lag a concurrent settings edit.
The disposable standard-account test runs actual backend queries for missing,
disabled and requested config, checks old tickets and expiry despite continued
heartbeats, revoke and shutdown invalidation, byte preservation and cleanup.
The existing junction negative now first reads the owned fixture through the
alias and verifies original bytes (positive reachability control).

The joined owner loop is shared with a portable controlled-transport test;
the production alias still hardwires the protected Windows connection. Every
terminal transition clears the cached intent, pending ticket and expiry under
the same owner mutex. Responses that have already exceeded the lifetime are
not stored. The existing protocol test now holds the actual owner's in-flight
query until a newer refresh, a revoke or shutdown is queued, verifies the
obsolete response cannot be observed, and exercises missing reply and failed
subsequent OFF proof. A test-only clock advances during the held query to
verify freshness is not measured from receipt. This does not substitute for
the actual protected Windows transport tests or establish provider authority.

## Ordinary server OFF-only lifecycle

After the existing singleton IPC window, candidate UI and Rime initialization
have succeeded, the ordinary x64 WeaselServer message-loop scope owns a small
background lifecycle. A failed runtime-ready check, non-x64 build, missing or
unsafe fixed product image or ordinary-user check leaves it inactive. The
diagnostic and command-only utility early exits never enter that scope.

The lifecycle verifies the protected server first, then reads only the same
fixed, validated nonsecret settings intent on its background thread. Missing,
invalid or disabled settings start no child. An observed valid master ON starts
one ProductWorkerBackend, whose existing authenticated child remains strictly
OFF (status/revoke/stop only). A nominal 500 ms settings poll stops the
backend on disabled/unavailable input, and a valid disabled observation
re-arms a later ON. A failure is terminal until such an OFF/ON transition or
the next ordinary service start; no launch storm. The worker owner still
revokes and stops, with exact kill-on-close fallback. After the message loop
returns or unwinds, the scope wakes and joins its background owner; no
process, settings or pipe I/O on key/focus callbacks. Polls and OS operations
are not hard real-time. No generation authority, suggestion request, real
input, credential read, network, or device is enabled.

The protected hosted normal-service fixture uses a disposable standard
account and exact production binaries under the verified x64 layout, with
only generated offline Rime data. It tests missing and disabled settings,
ON and exact same child beyond its idle limit, disabling and malformed
settings, explicit OFF/ON recovery, second server and normal quit, plus
a writable-worker refusal while the normal server remains running. It
checks no settings alteration at shutdown and no original Rime profile.
This is lifecycle evidence, not actual desktop typing or real provider readiness.
