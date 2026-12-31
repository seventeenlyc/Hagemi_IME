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
