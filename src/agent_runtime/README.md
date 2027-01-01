# Local Agent closed tools and candidate authorization

This is the first deterministic local Agent execution slice, independent of
the provider suggestion codec. It parses one bounded JSON tool plan from an
untrusted upstream planner. It never interprets a model-produced command,
script, path, URL, permission, payload, external tool name, selection text or
scope. No arbitrary shell, file, network, OS tool, clipboard, or input injection
is exposed. No model API or real user selection is used in tests.

Accepted plans (examples):

- `{"tool":"calculate","op":"add","a":27,"b":15}`: checked signed 64-bit integer arithmetic, add/subtract/multiply/divide_exact only; rejects overflow, zero division and nonintegral quotient rather than truncating.
- `{"tool":"normalize_ascii_spaces"}`: trim/collapse ASCII spaces in the trusted explicitly supplied selection, preserve non-ASCII bytes.
- `{"tool":"ascii_case","mode":"upper"}` or lower: ASCII only, no Unicode locale-dependent casing.
- `{"tool":"count_codepoints"}`: validated Unicode scalar count, not grapheme count.

Unknown/extra fields, duplicate keys, malformed/floating/bool integers and
unsafe UTF-8 are rejected. Reuse the pinned strict provider JSON parser with a
smaller plan cap (1024 bytes) and consent text validator. Results are computed
locally, not hallucinated by a remote model; maximum selection/output 512
bytes. Text transformations cannot supply text through model arguments. The
trusted host must provide an explicit nonsensitive selection and authoritative
focus/session/revision/permission. This module does not obtain a selection.
The calculator does not require one. It does not send text anywhere.

The runtime defaults OFF, only accepts the fixed
`hagemi.ime.agent.insertion.v1` scope, owns the existing AgentConsentModel,
and emits an exact DisplayPlan for a candidate insertion (not any external
tool mutation). Host must display the full immutable candidate and summary.
Only a genuine user gesture can call approve; preview/approval/consume are
separate. One-use authorization binds output bytes, session, revision, scope,
focus and permission epoch. Selection changes revoke plans even if a buggy
host did not increment the revision; disabling, focus change, expiry and
dismissal also revoke irreversibly. The returned text is not a commit; the
actual host must serialize final selection with current authority. There is
no production Worker or UI integration yet. Destruction/invalidation best
effort overwrites the stored selection, but model/allocator copies are not
guaranteed erased. No claim of real-data privacy certification.

Tests exercise actual pure tool execution, overflow at signed limits,
strict JSON/tool allowlist, selection-source separation, exact payload,
one-time 8-thread consumption, disabled state, expiry and context change.
Dedicated hosted Linux/Windows Debug and Release CI with locked JSON.

## Asynchronous planner response binding

The host admits a planner request explicitly with `begin_plan_request()` and retains its in-memory instance/sequence ticket outside the untrusted model JSON. A new request immediately revokes previous previews/approval tokens and replaces the prior pending request. Only the exact latest ticket may be received once with `preview_reply(ticket, plan)`, even if the JSON is rejected. A fixed five-second monotonic budget starts at request admission (not reply arrival); the runtime checks again after preview creation and discards a crossing result. An exact pending ticket may be cancelled without affecting a newer one. Context/selection changes, explicit invalidation and disable all discard pending tickets. Clock rollback fails closed; one checked clock adapter records the high-water mark of every outer and inner consent sample, so an inner crossing followed by a backward outer sample cannot expose a preview. After a reply, the existing exact human approval and one-use consumption still apply. Synchronous local `preview` is not an asynchronous transport entry point. Tickets are correlation, not a wire credential or proof of nonsensitive focus. This slice performs no provider request or live user text access and adds no UI or production callsite.

## Joined offline planner owner

`AsyncLocalAgent` encapsulates the runtime with one physical worker and one latest pending job. An injected cooperative synthetic callback receives only a bounded explicit instruction (512 UTF-8 bytes), never the host selection, ticket, authority, or consent. No network implementation is supplied. Submit replaces prior work and consent; cancel is exact-ticket, and context publication/invalidation or disable retires outstanding jobs and signals active cancellation. `planner_request_live` checks the original deadline before dispatch, on completion and at host poll without extending it. The host polls the exact ticket once and only then obtains an ordinary local preview; approval and exact one-use consumption remain separate user-gesture operations. A context publication conservatively revokes even an identical re-publication; do not use as heartbeat. The callback executes outside the owner lock, must not reenter the owner, and must return cooperatively in bounded time (destruction joins; it cannot forcibly stop an arbitrary callback). Result is bounded before publication, strings best-effort wiped, and no automatic commit, user data source, live model, or TSF/UI integration is included. Tests exercise a blocked physical callback, replacement of queued work, exact cancel, deadline/disable/context rejection, exception/oversize replies, recovery, one-use selection approval and cooperative shutdown.

### Terminal polling contract

New hosts use `poll_status(ticket)`: only `Waiting` permits further
polling. `Delivered` returns one exact preview; repeated reads report
`AlreadyPolled` without a preview. `Rejected`, `Fault`, `Expired`,
`ClockRollback`, `Cancelled`, `Revoked`, `Superseded`, and
`UnknownTicket` are terminal. Rejected/fault replies may contain a
non-authorizing diagnostic preview; only Delivered can supply a display
plan. Exactly one most recent terminal ticket/status is retained without
candidate data; older/foreign tickets become UnknownTicket. The older
optional poll is compatibility-only. Terminal history is not consent and
does not extend the original five-second deadline. An independent barrier
test advances the clock while a cancelled exchange is still blocked and
waits for the worker's dequeue sample without host polling/cancellation;
the queued expired exchange must never start.

## Explicit command host adapter (offline)

`AgentHostAdapter` is the backend integration surface for a trusted host,
not a UI or TSF implementation. Default OFF. A fresh monotonic observation
must positively classify the desktop/window/field as ordinary and unlocked
and carry explicit Agent permission and exact session/focus/revision/epoch.
Unknown, denied, stale, replayed and future samples fail closed. A trusted
explicit command gesture supplies the instruction and optional selected
text; only the instruction enters the synthetic planner. A newer command
retires the earlier one, with no automatic insertion. Fresh observations
may renew the one-second host evidence only before expiry; they never
submit a command or confirm a display. The host must deliver focus-loss/
lock/revocation immediately via invalidate and schedule tick even with no
poll. Clock rollback poisons the adapter until reconstruction.

Poll requires the current ticket and fresh evidence; only Delivered
exposes the full local immutable display. A separate genuine confirmation
gesture supplies that exact display and ticket, along with re-observed
authority. The adapter serializes approval and one-use consumption without
exporting a reusable token and returns only a candidate authorization, not
an insertion. Actual insertion remains the responsibility of a trusted
host serializing its live authority and gesture; no production hook,
device, live provider, clipboard, or actual selection collector is added.
The injected clock must be thread-safe and outlive the joined owner.
The synthetic tests cover denied/replayed/future evidence, independent
expiry/cancellation, forged ticket, exact display tampering, permission
change, focus invalidation, disable/re-enable, rollback and one-use output.

### Immutable initial dispatch grant

The explicit host command binds its original observation's absolute
one-second deadline to the queued planner job (overflow fails closed).
Admission and the actual worker dispatch gate check that deadline with the
same monotonic clock, in addition to the original five-second request
deadline. Heartbeats can keep host evidence fresh for polling/confirmation
but never extend the initial dispatch grant. A callback admitted before that
deadline retains its existing bounded cooperative cancellation/reply
contract. The worker-side sample is the dispatch admission linearization
point, not a promise of atomic physical external I/O or a live transport.
The independent blocked-worker test renews the host sample, advances to
the original grant deadline, releases the earlier exchange, then waits
for worker sampling without host polling or tick; the queued callback
must never start. The original low-level offline submit API retains its
default behavior without a caller-supplied bound.

The shared host clock exports a read-only sticky rollback flag to the joined
runtime (whose lifetime is shorter than the clock owner's). The inner
checked-clock gate checks it as well as its own high-water mark. Thus a
host-only high-water sample followed by a rollback that looks monotonic to
the inner runtime still refuses dispatch. A blocked-worker regression
checks actual callback count after join and continued refusal after clock
recovery and enable cycling.

## Authenticated offline planner channel
The opt-in `OfflinePlannerExchange` implements a closed message format for
the existing joined planner callback. An authenticated fixture channel
carries only a bounded explicit instruction and an untrusted local-plan JSON
reply, UTF-8 encoded as canonical lowercase hex with an independent
non-reused transport instance/sequence. It never conveys a selection, focus,
permission, approval token, candidate, credentials, or OS command. This
transport correlation cannot replace the original AgentHostAdapter's
one-use planner/approval checks. Invalid/mismatched/replayed responses,
cancellation during I/O or transport failure retire the channel permanently.
No autonomous retry or reconnect occurs. The Windows adapter accepts an
already authenticated channel created by a trusted exact-process launcher;
its two operations share a 1500ms steady-clock budget (Windows cancellation
drain is not a hard real-time guarantee). No production Worker call site.
The Windows-only test launches the exact child fixture, sends two synthetic
instructions (never selected text), verifies local preview and separate
one-use consent, then mismatches a reply sequence and proves channel refusal.

### Read-only settings-bound local fixture
`SettingsBoundOfflineAgent` owns the existing `AgentHostAdapter` and lazy
`ControlSession` over a caller-owned private isolated AppSettingsStore.
Default OFF. The unchanged settings schema has no dedicated Agent flag:
the master AI flag is necessary, plus an explicit offline fixture opt-in
and an injected synthetic planner; the cloud flags never authorize a real
Agent. Every gesture still requires valid trusted focus/permission, exact
selection context, separate preview and one-use approval. Reload revokes
the old plan before read, uses the real monotonic ControlSession generation,
and bounds the new authority to at most 10000ms measured **before** I/O.
A shared checked clock permanently denies this owner after zero/rollback.
The existing joined worker's dispatch deadline is clamped to the earlier
settings expiry without extending the normal reply budget; polls/approval
and the explicit host idle tick recheck expiry and cancel blocked work.
The worker callback remains cooperative, not a hard cancellation guarantee.
`planner_idle()` is a status-only joined-worker drain observation: it does not
renew or revoke authority, read settings, or consume a candidate.
No credentials or system paths are discovered; no settings are written,
no real network/input/device/production Worker/UI integration.

The Windows-only native planner test also launches an independent second
exact-process child for the settings-bound owner. It uses an isolated
settings.cfg, rejects missing authority, master OFF, denied gestures,
exact TTL expiry and malformed settings before transport, and demonstrates
that reloading identical bytes retires an old preview. A new generation
can authorize a fresh local one-use candidate, but cannot reopen a failed
transport. The child checks the precise three-request wire sequence; the
selection and approval remain local. The parent independently checks the
exact callback sequence after the joined worker exits, including the refused
closed exchange. The original native host test remains.

### Independent idle expiry owner

The settings-bound Agent can explicitly select `IndependentBackendTimer`
for a joined backend timer. Nothing starts without the existing fixture
opt-in and synthetic planner. The timer waits for a settings lease, then
samples the same serialized settings and host-focus expiry gates every
25 ms nominally, even while the planner callback is blocked and no host
poll occurs. No sampling or reload grants permission; focus expiry only
retires the command, whereas settings expiry or clock rollback disables
its authorization. Destruction revokes and joins the timer before the
planner owner is destroyed; perform it off the UI/key path. Cooperative
cancellation does not guarantee a physical interruption or hard deadline.
The manual fixture mode remains for deterministic scripted clocks. Tests
observe the actual blocked callback cancellation token before releasing it
(with no host expiry call) for settings expiry, focus expiry and rollback,
then check stale result refusal and explicit fresh reload recovery or
permanent clock-fault denial. No OS focus classification, real providers,
credentials, input or production startup is introduced.
