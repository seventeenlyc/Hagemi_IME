# HAGEMI-IME-001 QA / integration status

**Draft foundation, not ready to merge as a working system IME.**

- Small Hagemi delivered Weasel 0.18.0 route, source stubs and palette. Independent review highlighted fail-closed privacy, exact response matching, native build and provenance.
- Doulong verified annotated upstream tag resolves to `4a21139c6cbd7157da36e404369e9ab596b931e6` and locally fetched that source. Upstream unchanged; no Weasel DLL build/install/register occurred.
- Original 3 C++ tests passed locally. During QA, found unknown privacy context treated as safe; late/future responses accepted; unbounded pending/cancel maps; sensitive focus change did not invalidate state; JSON control bytes not escaped. Fixed these in the prototype, added timeout/focus/forged-response/bounded-memory regression assertions. Re-ran 3 C++ test programs and actual mock-worker subprocess smoke (bounded line, blocked unknown, public pinyin, oversized frame, worker restart): all passed via `make test` on Linux.
- Worker is a standalone local stdio mock. It has no model/network/credential/microphone access and does not echo blocked input. The in-memory client contract is not yet connected to this process or native Weasel; do not treat the subprocess test as native TSF or nonblocking Windows integration proof.
- Privacy: only positively classified synthetic public context allowed; production classification, focus cancellation across real TSF sessions, browser/private/secure desktop and deny-list integrations are not implemented. Agent/ASR/Live are interfaces and mock-only, no actual host write capability. Real approval tokens and explicit insertion UI must precede live features.
- Native x64 and x86 Weasel build/installation/typing, performance P99, actual worker transport/crash isolation under TSF, theme loading/rendering, final dependency hashes and binary Corresponding Source remain unverified. Draft PR CI covers cross-platform prototype compilation/tests and exact upstream source pin/palette syntax; it does not certify a Windows input method. Do not merge for release until native acceptance.
- No paid API calls, repository secrets, global installs, or unlicensed graphics.
