# Native association request/reply boundary

Strict bounded codec and host gate for a future authenticated protected
Worker suggestion channel. The current production Worker endpoint does not
accept these messages; it remains OFF-only until the trusted host focus,
consent and settings authority is integrated. There is no external service,
credential lookup, actual input, or production call site in this module.

- The suggestion role is assigned out-of-band after authentication, never
  accepted as a message field. The request uses the existing
  `WorkerSuggestionRequest`/runtime stamp fields:
  instance, config generation, context generation, session, revision,
  sequence, request ID, and bounded ASCII pinyin only. No provider/model,
  URL, surrounding text, window/focus classification or control command.
- Canonical ASCII tokens and nonzero uint64s; strictly bounded record,
  no tabs, duplicate/trailing fields, leading zeroes, embedded NUL or
  control bytes. Reply echoes the precise identity, returns only a capped
  remaining TTL and 0–3 strictly validated unique plain UTF-8 candidates
  encoded in lowercase hex. It cannot grant an insertion or write action.
- Worker must call current `ProviderWorkerSession::can_display_result`
  before encoding; result identity and expiration are checked again by the
  encoder. The trusted host consumes one reply under the exact current
  authority, session, revision, latest sequence and latest request ID,
  rejects stale/replayed/forged/expired input including supersession at the
  same revision after an old response was encoded. The current sequence and
  ID must come from the trusted host owner (not wire data or the saved gate),
  serialized with request replacement.
  Steady-clock epochs across processes are not assumed to be identical;
  conservative host expiry is the minimum of host request deadline and
  host request start + worker-reported remaining TTL, not receipt + TTL.
- A valid reply is still only a candidate for display. The host selection
  operation must recheck current authority, exact candidate and time before
  explicitly authorized insertion. This codec is not peer authentication
  and does not prove TSF focus privacy, user consent, actual on-screen
  input, cloud connectivity, or real provider readiness.
- Owned reply candidate and intermediate frame strings are erased on
  rejection/cleanup as best effort for live bytes, not all historical or
  caller copies. All tests are synthetic and no model/audio/device/user PC
  is accessed.

The explicitly opt-in OfflineAssociationDispatcher rejects invalid/denied/stale
requests before Worker execution and checks authority again after result
serialization; its response error categories reveal no input/credential
content. The integration test roundtrips through the actual ProviderWorkerSession, pinned
real Gemini request/response wire codec, synthetic temp settings and in-memory
credential, and deterministic fake provider transport, then revalidates the
reply and revocation. It checks that the denied role or revoked authority
never increments fake calls.

The transport and final commit remain separate next integrations; the
existing production protected Worker protocol is deliberately unchanged.

## Trusted focus lease (offline fixture only)

`TrustedFocusGate` accepts **in-process** observations from a separately
trusted host adapter. A wire client cannot supply a focus classification, an
observation sequence, a timestamp, or user permission. The sample must
positively classify normal/unlocked desktop, ordinary text field and
nonprivate window, with an explicit association permission. Unknown,
password, sensitive, private or locked evidence denies and revokes. A real
TSF adapter must conservatively prove these independently; ordinary input
scope alone cannot prove a browser window is nonprivate. This patch does not
implement OS classification, collect any surrounding text, or change UI.

The observer owns a monotonic event sequence, strictly increasing
focus-instance identity across focus loss/revocation, and monotonic revisions
within a focus. Invalid/old observations retire the previous focus rather
than allow delayed positive evidence to resurrect it. The gate uses an
absolute maximum 1000-ms freshness window from sample time; genuine fresh
identical samples renew without changing the Worker context generation,
but after expiry a new generation is required. The clock is trusted and
rollback latches closed. The coordinator must call `tick` on its own bounded
backend timer and invoke ordered `invalidate` on focus loss, lock and consent
revocation; lack of a timer is not a verified cancellation bound.

`FocusBoundOfflineDispatcher` binds the existing strict role-aware wire
dispatcher to the focus lease at request admission and again at return,
wiping any reply when stale. The runtime independently rechecks its own
instance/config/context/session/revision and cancellation. Before display or
one-use selection, the trusted host must independently recheck the exact
current stamp, latest sequence and request ID via the existing ReplyGate. There are no real provider calls,
OS credentials, real user input, hardware, or normal production server
call sites. This test uses the same deterministic fake provider with
synthetic settings and clock, including expiry during a callback, simulated timer revocation and all
denial branches. Actual focus event sources and timer behavior remain
unverified; real provider and production focus gates remain OFF.

## Native Windows cross-process association fixture

Windows CTest additionally launches the exact test executable as a child and
binds its private duplex message pipe to the two live process handles using
the existing Worker channel. The child uses a new temporary fixture root,
synthetic settings, an in-memory synthetic key and fake provider transport.
A separate test-only harness controls synthetic focus/permission/stamp
observations; those control records are not association protocol commands.
Only the authenticated parent is assigned the suggestion role for this test.
The actual strict association frames cross the Windows pipe, pass through
the focus-bound dispatcher and real WorkerSession, and are checked by the
parent's one-use reply gate. Tests cover denial before positive focus,
same-revision supersession after a response crosses the pipe, revoke,
reauthorization and refusal of old generations. No product endpoint is
modified or enabled. Linux runs the existing portable tests only; it does
not claim the native pipe test passed. No real provider, focus classifier,
credentials, user input, device or public release is involved.

## Independent backend focus timer fixture

TimedFocusAuthority is OFF by default; the isolated fixture must explicitly
opt in. It owns the focus gate and offline dispatcher, serializing
clock sampling with gate calls. An independent joinable backend thread polls
the lease every 25 ms (nominal, not a hard real-time scheduling guarantee).
No provider call holds the coordinator mutex; stop invalidates and joins
before destruction. The fixture advances only its synthetic clock while a
fake transport callback is still in flight, witnesses cancellation before
the provider returns, and rejects stale messages after reauthorization.
This is a backend timer test, not an OS focus classifier or production
service. No real input, credentials, hardware or network.

## Synthetic host selection lease

HostSelectionLease consumes the strict ReplyGate once, holds only validated
candidates, rechecks the current full stamp/session/revision/sequence/ID
and focus/permission and enforces conservative TTL and a monotonic host
clock on display, explicit selection and final consumption. The selection
ticket contains no candidate text; a separate opaque display ticket is
required for explicit selection, preventing delayed gestures selecting a
new lease. The per-lease marker prevents
cross-lease reuse even with the same binding. The host must serialize
these operations with its authority changes and actual edit lock, erase
display snapshots on invalidation and never defer the consumed text to a
later edit. There is no actual TSF insertion, hotkey or UI call site.
Cancellation/expiry is terminal, including same-revision supersession;
no wire frame grants an edit. Tests are synthetic, without any user input.

## Composed native pipe lifecycle probe

The same test-only authenticated Windows child now owns TimedFocusAuthority;
its synthetic idle expiry advances only the fixture clock and polls Worker
state without calling the gate. The parent passes actual pipe replies
through HostSelectionLease, produces a synthetic display/selection marker,
then rechecks the child stamp before the simulated edit. Tests reject
a selected candidate after timer expiry, recover a new generation, reject
an old display gesture, consume the new exact candidate once, and count
four offline transport calls. The portable cross-lease negative independently
uses the same slot. No real TSF edit/UI/production channel is implemented.

### Latest-only async backend queue (offline)
`LatestAssociationQueue` is an explicitly enabled, joined owner using the actual
focus-bound offline dispatcher. It holds at most one in-flight request, one
pending latest request and one unconsumed result. Submitting supersedes queued
and completed work and cooperatively cancels the active token, without waiting
on provider I/O. Revoke clears all tickets; invalid/denied submit also clears
prior work. No automatic restart, no callbacks into host UI. A returned raw
frame must still go through the owner's exact current ReplyGate /
HostSelectionLease; local tickets are not authority. Host must serialize
composition/revoke/poll with its own state and join the queue off the input
thread; cooperative transport cancellation does not imply a hard join deadline.
Owned live frame/reply bytes are wiped on release (not arbitrary allocator/OS
copies). Default construction is OFF and creates no thread.
The test blocks a synthetic transport within the actual WorkerSession/real
wire path, submits two newer requests while the first is
blocked, checks cancellation and actual calls (middle never executed), verifies
the latest exact reply, revokes a blocked request and joins. No real input,
network, credentials, normal startup or UI integration.

### Serialized host session (offline)
`AssociationHostSession` composes the actual focus-bound queue and selection
lease. The trusted caller supplies a current binding and a bounded TTL;
poll returns only gated display candidates and an opaque display ticket, never
raw wire bytes. Select requires the explicit gesture and current exact binding;
consume checks the source focus authority again, and closes on any attempt.
The caller must serialize composition changes, focus invalidation and the
actual host edit lock with this owner, clear copied display on invalidation,
and destroy/join off the input thread. Independent timer/reload checks are
repeated before releasing results; this does not implement the actual TSF
edit boundary, OS focus classifier or provider access. Default OFF.
The fixture runs actual offline WorkerSession and pinned real wire, verifies
cross-request same-slot display rejection, single consumption, no native
gesture selection, source-only focus revoke, expiry, and mismatched binding.
The queue test additionally isolates queue-only cancellation while focus
remains valid and verifies a completed unconsumed reply is erased by a
rejected submit. Readiness exposes no reply bytes and is not permission.

The host owner retains the decoded effective deadline (including the worker's
shorter TTL) across final display/select/consume clock checks, including after
one-shot lease cleanup. Tests advance the host clock between samples while
focus remains valid, independently rejecting all three boundary crossings.

### Single timed host owner (offline)
TimedAssociationHost shares a single timed focus authority across the actual
latest-only queue and host selection gate. The serialized trusted adapter
supplies focus evidence and synthetic pinyin, never request IDs, stamps or
sequence. It derives the current identity and strictly increasing request
sequence itself and clears prior work on invalid input or changed authority.
The default remains disabled. The host-facing test exercises actual timer
expiry without host polling, stale display rejection after replacement,
one-use consumption, worker generation reload requiring fresh evidence,
and denied focus. This is an isolated application-side
backend contract; no TSF adapter, UI, real permission, provider or device.

The composed host optionally returns its effective monotonic display deadline
only with a successful display ticket; absent/rejected/faulted calls zero it.
It is an informational upper bound, not consent or a reason to retain a
snapshot after focus loss. The test proves the independent focus timer revokes
at 2000 ms while that exact candidate deadline is still in the future.
A test-only authority subclass throws during binding lookup before the nested
host runs. The actual wrapper clears any old caller output, retires focus and
cancels work on poll/select/consume failures, and recovers only with a new
positive focus instance. Production-name alias remains fixed to the timed
focus authority and the fixture remains OFF by default.

### Explicit bounded settings lease for the timed association owner

The new ExplicitBoundLease fixture mode requires a successful explicit
reload of the actual isolated AppSettingsStore through ProviderWorkerSession
before any association. Its borrowed Worker must be exclusively controlled
by that authority (no independent reload or host-context mutator). The
existing external fixture mode remains compatible. Reload is a serialized
backend-owner operation, not a UI/key-thread API; it retires focus and the
prior request before reading and does not write the settings file. The lease
starts before the read (1–10000 ms), and zero or backward clock samples
permanently deny the lease owner. Existing worker provider/model validation
and both settings switches remain required. Focus renewal or a heartbeat
cannot extend settings authority. The same independent timer also revokes
the Worker and cancels active offline transport at settings expiry, even
while the focus evidence is still valid; final host checks reject old
display/selection on expiry and reload. This is not hard real-time guarantee,
a live file watcher, production settings IPC, or authorization for cloud
calls. Native product startup remains OFF; only isolated synthetic transport
and credentials are used here.

The Windows native-pipe fixture additionally starts a separate authenticated
child in explicit settings-lease mode, using its own temporary settings file
and the synthetic provider only. It proves pre-reload denial; same-content
reload revokes a previously selected candidate before host consumption; the
independent child timer revokes the Worker at settings expiry before the
focus and candidate deadlines; missing settings and restoring the file
without a reload remain denied. Fresh reload and independent focus evidence
recover the channel, with exact host selection and one-use consumption.
This is a cross-process test of the existing backend contract, not a
production wire control protocol or real keyboard/TSF acceptance.

## Actual native TSF hosted fixture route

The modern fixture is compiled only when the existing locked provider JSON
include is supplied by the hosted fixture build. An explicit
`HAGEMI_NATIVE_ASSOCIATION_HOST=1` request without that build or the exact
hosted fixture environment and synthetic host command fails closed; it does
not fall back to the legacy subprocess. Ordinary TSF applications remain
unchanged. The native preview uses the actual TSF read/write edit-lock
callbacks and dedicated focused Edit, positive chat InputScope and Default
input desktop checks. This is deliberately *not* a general production
private-window, password or lock-screen classifier.

Only the fixed synthetic `n` / `ni` input is admitted, against an isolated
new settings directory, in-memory fixture key, real wire codec and fixed
fake transport. The real TimedAssociationHost runs its own asynchronous
queue, focus timer, generation/TTL/reply and one-use selection lease.
Native display is bounded by the decoded host deadline; the selection lease
is consumed within the existing actual TSF write-lock callback before
insertion. No user settings, real credential, cloud call, surrounding
document text, UI implementation or installer changes. The legacy
subprocess E2E tests run first; a second set requires actual modern lease
publication, password focus revocation and exact once-only click/Alt+1
consumption and subsequent native typing. The new fixture remains
in-process; this is not a production Worker suggestion endpoint or
normal-server integration. Actual Windows hosted evidence is required.


### Hosted native fake Worker subprocess bridge

The explicit modern native TSF smoke uses an actual, per-dispatch,
authenticated provider-fixture Worker child, launched by the existing
asynchronous association backend, not the TSF callback. The only wire
commands are fixed synthetic N/NI and DONE. The child owns an independent
offline real-wire Worker execution and returns its result in the synthetic
OpenAI response envelope; the host's existing timed focus/selection gate
and outer Worker authority remain the sole local display/commit authority.
No request prompt, key, model ID, settings path, arbitrary text or production
permission is sent. A child failure/cancellation/elapsed original deadline
is fail-closed; there is no in-process fallback for the modern native path.

The fixture-only entry checks hosted mode, inherited least-rights live parent
handle, exact peer SID/session and PID via the authenticated local pipe,
and the fixed sibling host/Worker image paths. A creation-time kill-on-close
job contains the child. This is an isolated fixture, not protected production
image attestation or a hostile-same-user security boundary. The parent waits
for the exact child's successful exit on the existing backend thread before
returning a response, and preserves all local focus revocation and explicit
edit-lock selection gates. All three actual TSF hosted scenarios require new
authenticated-child completion evidence; legacy mode remains unchanged.

This does not add the normal WeaselServer lifecycle, a suggestion opcode to
the protected production Worker, a production settings/credential broker,
real input, a real provider or network/device access. The hosted-only macro
and existing fixture build remain the gate. No new build hook is needed.
