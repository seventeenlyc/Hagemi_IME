# Voice PCM device boundary

The ASR and Live backends need a cancellable physical capture interface
separate from the older synthetic voice fixture. This module adds a
single-use, backend-thread-owned capture lease and a Windows WASAPI adapter.
It does not change the IME UI, installer, user profile, dictionary, or provider
transport.

- The caller must have started an exact active `VoiceSessionModel` session
  through its single-use confirmation, and explicitly authorized the device.
  Neither a raw handle from IPC nor an unknown focus is authorization; only
  the trusted backend may instantiate the lease. All admission and read
  boundaries revalidate the exact model handle; the downstream ASR/Live
  runtime must additionally accept the frame metadata and re-check its own
  current session before producing a request.
- One `CaptureArbiter` per trusted voice backend arbitrates physical ownership
  between ASR and Live. Logical cancellation does not release the lease until
  owner-thread cleanup completes. The session model atomically consumes the
  exact confirmed session capture grant once, even across newly constructed
  leases or arbiters. Only a newly confirmed session can acquire again.
- Fixed PCM16LE 16 kHz mono, at most 3200 bytes/frame, bounded read wait of
  100 ms, 128-frame hard limit, and a five-second ASR capture cap. A Live
  coordinator may select its own smaller bound up to the model hard cap.
  Full/partial buffer failures cannot produce an accepted partial frame.
  In-memory frames are noncopyable and wiped on rejection/destruction. This
  does not claim zeroization of OS or downstream buffers.
- Explicit cancellation immediately revokes only the admitted exact model
  session and signals a permanent device event. The backend owner closes
  once, including partial open failure. No capture buffers survive a returned
  stale/cancelled read. A caller that completed capture can explicitly close
  the device without revoking the model; the downstream ASR result still has
  to pass the existing candidate/expiry gate. No direct text insertion.
- Windows implementation uses the default communications capture endpoint,
  shared exact PCM conversion, event-driven reads, silent frame handling,
  validates packet size and later discontinuities, releases the acquired
  packet on every success or refusal. Only the owner thread touches COM
  resources. A separate cancellation event wakes the wait; COM activation,
  initialization, Stop and Release do not promise a total physical wall
  clock guarantee. All owner-thread operation calls and cancellation callers
  must finish before destroying the lease and its borrowed device/model/arbiter.

**Hardware is still compiled OFF.** The standalone Windows target compiles
and links the actual adapter source but tests its immutable gate only, with
no default endpoint enumeration, microphone access or real audio. The model
tests use in-memory fake device data and cover wrong/stale session, lack of
permission, pre-cancel, partial open, timeout, bounds, erased rejection,
blocked open/read cancellation, exact replacement safety and cross-feature
exclusion until cleanup. Linux Debug/Release/UBSan exercise this same lease.
No real API, credentials, audio recording, microphone, or OS interaction on
the owner's computer. A later authorized product integration must validate
real device lifecycle, OS privacy/consent and cancellation on an isolated
desktop before unlocking the immutable hardware gate.
