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
