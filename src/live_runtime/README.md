# Offline Gemini Live WebSocket protocol and playback guard

An isolated transport-neutral implementation of a bounded subset of
BidiGenerateContent. References: [Live WebSocket API](https://aistudio.google.com/api-reference/live)
and [Live audio format / manual activity](https://aistudio.google.com/docs/live-api/capabilities).
No model ID or live availability is assumed. No WebSocket connection, audio
capture, actual sound playback, microphone, credentials, cloud APIs or
production Worker changes. All test bytes are synthetic.

Setup sends a validated model resource, AUDIO modality, manual
activity boundaries, and no tools, stored context, transcription, or
resumption. Wait for setupComplete; send activityStart, bounded 16kHz
mono PCM16LE realtimeInput.audio and activityEnd. The initial product
slice is turn-based push-to-talk, not always-on or full duplex. The existing
VoiceSessionModel governs consent, exact LIVE (not ASR) handle, expiry and
input frame/duration budget. A fixture opt-in is required (defaults false).

Receive only strict documented message subset: one setup, bounded usage
metadata, 24kHz PCM16LE modelTurn.inlineData (max 4800 bytes per part, two
parts/message), generation/turn completion, interruption, and goAway. Reject
unknown fields, duplicate keys, malformed/noncanonical base64, text, tools,
history, other modalities, background activity and resumption; close the
logical session on unexpected protocol shape. Input/output formats and
provider fields are only contract hypotheses until a separately approved
live smoke test. Bounded SAX parsing shares existing depth/node/key limits
and enlarges only the audio string budget.

At most 48,000 bytes of queued plus outstanding playback and 480,000 total
received bytes/session; no truncation or unbounded buffering. A single
in-flight playback ticket bound to exact session, generation, sequence and
PCM must be rechecked before playback and acknowledged once. Interruption
clears queue and outstanding ticket and discards old audio until turnComplete.
A new turn requires a drained queue. The trusted ordered transport driver
must retain receive ordering and capture generation at receipt (not from a
provider-provided or user-provided identifier). A late frame from a prior
generation is rejected. Actual future audio device integration must physically
stop playback on interruption/lock/focus/permission changes; this model only
revokes logical authorization. Host must use a sole coordinator for the
session, not independently mutate the same model channel. No actual speaker
or OS input event is invoked. Buffer overwrite is best effort, not secure
erasure of caller copies.

Dedicated hosted Linux/Windows Debug and Release tests check actual wire
JSON and canonical Base64, setup ordering, exact authority, bounded
playback, stale generation, corrupted ticket, interruption, duplicate
acknowledgment, focus/lock revocation and unexpected tool message.


An explicit transport terminal callback also accepts only the exact session
captured at socket creation. Abrupt close without GoAway (including the
documented Gemini inactivity close), transport failure or local timeout
takes the same closed path: revoke that session's logical microphone and
all outstanding/queued audio; no automatic reconnect, resumption, or
billable keepalive. Old-socket close callbacks cannot terminate a newer
confirmed session. Fake-clock tests exercise an immediate abrupt close and
one after 120 seconds (the local session may expire earlier). Actual socket
driver and physical device cancellation remain separately unimplemented.


The receive framer mirrors text/binary fragment categories of a future
WinHTTP WebSocket adapter. It assembles at most the codec's 16 KiB byte cap
and 32 fragments, enforces one text/binary type per message and requires
completion within two seconds (the backend timer calls tick). It captures
the turn generation at the first fragment, never retags a partial message,
drops a complete stale-generation result, and closes on fault, close,
malformed framing, overflow or timer anomaly. The framer is one-shot per
confirmed socket, has no automatic reconnect or network API, and wipes
its owned partial message on every terminal path. Its tests split actual
setup/audio JSON, reject mixed types, fragment and byte overflows, embedded
NUL, partial-message timeout and stale retagging.

## Synthetic playback owner

`OfflinePlaybackDriver` consumes only exact session-bound playback tickets from the existing queue. The trusted backend timer calls it even without new transport traffic. It admits no work without an explicit uniquely owned synthetic sink; the sink must be nonblocking, copy bounded PCM and release bytes on completion. The driver rechecks authority before and after every sink admission/progress operation; only actual sink completion is acknowledged. Interruption, focus/lock/expiry, transport closure and sink fault discard owned PCM and call abort; an old driver may close only its own exact session. Queue/drain rules remain in OfflineLiveSession. Tests drive real wire audio bytes to a fake sink, validate FIFO completion, interrupt before and during begin/poll, reject delayed old owner and close on fault. This does not open an audio device or prove physical interruption; actual device consent, adapter and measured stop latency remain separate gates.

The serialized backend owner must prohibit sink callbacks from re-entering that same driver's `tick` or `close`. This is an explicit offline adapter contract, not a general reentrant API. Regressions now distinguish two different PCM chunks in FIFO order and inject an exception from progress polling after a real synthetic sink admission; the exact session closes and pending audio is discarded.

## Offline capture-to-wire turn

`OfflineLiveCaptureDriver` binds one already confirmed, freshly setup-complete
Live session to a one-shot `PcmCaptureLease` on a serialized backend owner.
Default OFF; requires explicit isolated fixture enable and device permission.
It emits only the existing activity-start, exact bounded PCM16LE frame and
explicit activity-end wire messages. Timeouts and natural exhaustion emit
nothing. The five-second capture cap is separate from the Live receive budget;
the session still enforces its own duration/frame consent. The device and
shared ASR/Live arbiter are released before activity-end. A successful
capture leaves the exact receiving session available for existing playback;
failure/revocation closes only its own active capture session. The trusted
offline caller owns wire delivery and must never replay frames after revoke;
this is one fresh turn, not automatic conversational microphone reopen.
Tests cover real synthetic frame encoding, full cap and timeout, cancellation,
failure and capture-to-wire-to-validated playback. A shared-arbiter integration
test in the ASR suite exercises independent confirmed ASR/Live sessions:
Live cannot open during ASR capture but can while the ASR exchange remains
physically blocked after explicit finish. No microphone, speaker, socket or
cloud provider is activated. Hardware consent and adapter latency remain
unverified.

## Offline single-turn host

`OfflineLiveHost` composes the one-shot capture driver, exact session,
bounded receive framer and playback driver into one serialized backend owner
with one uniquely owned synthetic transport and sink. Default disabled;
explicit fixture/device permission and a consumed Live confirmation are
required before setup. The caller sees typed statuses, never raw outbound
wire, arbitrary frame sequences or playback tickets. Setup and the explicit
begin/end gestures produce exactly one ordered message each; capture timeout,
exhaustion and repeated end never send. The trusted transport fixture attaches
its observation at receipt, not a provider field or the latest generation
when polled. Receive uses a fixed-size 16 KiB transient buffer and the existing
framer's fragment/time limits; stale completed messages are discarded.
Each send/poll and sink operation has exact local authority checks before and
after; idle ticks revoke and close capture, partial receive, outstanding
playback and transport without requiring traffic. This is a one-turn
synthetic adapter only: transport callbacks must be bounded and nonreentrant,
no automatic reconnect, hardware, sockets, credential access or provider
calls. The buffer wiping is logical owned-memory cleanup, not proof of actual
physical transport/device stop latency.

Tests exercise the real generated setup, fragmented setup ack, explicit
capture start, two distinct PCM frames, no-send timeout, activity end after
release, stale-generation response, fragmented valid audio and next frame,
FIFO synthetic sink completion, duplicate end, close, expiry, partial timeout,
oversized receive, send failure and reentrant-model revocation (not reentrant
host calls). Delayed old capture driver destruction is checked against a new
independent confirmed session. Real device/network integration remains off.
