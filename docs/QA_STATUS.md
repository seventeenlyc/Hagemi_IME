# HAGEMI-IME-001 QA / integration status

**Draft foundation, not ready to merge as a working system IME.**

## Latest verified gates (2026-12-26 20:08 UTC+8)

- Revision `55be3bdd`, [PR run 51929157705](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51929157705): all four jobs passed. Native x86/x64 build, temporary registration, exact Simplified Chinese TSF profile, real chat read-lock allowed, password Edit style denied, password InputScope denied in read-lock, default denied, both DLLs unregistered and COM class absent. This demonstrates actual scope gates, not typing-to-worker acceptance.
- Revision `efc80a22`, [PR run 51929832452](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51929832452): three non-native jobs passed; native compile failed due to Windows SDK max macro collision. Actual same-window D2D and isolated TSF tests were skipped at this revision. Parenthesized standard-library min/max calls are now used throughout the shared shelf headers; rerun pending.
- Revision `7798d25b`, [PR run 51931916896](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51931916896): all four jobs passed, including actual D2D same-HWND shelf present, unchanged native list/width, expiration size restoration, and repeated actual TSF scope gates and unregister. Synthetic candidate injection validated the renderer, not Rime-to-Worker data flow.
- Revision `fbb43de3`, [PR run 51936129052](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51936129052): native build, actual D2D panel, exact profile and chat/password/default scope gates passed; E2E host switched language, ActivateProfile returned S_OK and actual bridge activated, but first N event stage returned 15 before any worker request evidence. Cleanup succeeded.
- Revision `a22e9595`, [PR run 51939221615](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51939221615): native build, same-window D2D, registration/privacy/cleanup passed. Rime initialized and selected the fixture schema, foreground keystroke sink matched the exact service CLSID and service activated and connected. The fabricated TestKeyDown N returned S_OK/eaten=0 without reaching the service key callback. No worker submission evidence; actual data path failed.
- Next test uses the actual Windows keyboard-message route in the explicitly allowed GitHub-hosted disposable Windows desktop. Only synthetic N/I keys are generated, with strict repository/runner and owned foreground checks; no keyboard hooks, real input, credentials or owner-PC changes. The normal TSF message loop observes actual events, requiring the expected native Rime/worker/UTF-8 result and rendered D2D shelf followed by new password-focus cancellation and visual clearance. New CI pending. Explicit atomic AI selection and production provider remain separate.

- Provider wire r1 received; QA found escaped-string fixture test failure, fixed by reading decoded actual Gemini prompt. Verified official JSON v3.12.0 pinned SHA256, added full-response metadata tests, stricter pinyin/model/context limits and 3,000 deterministic response perturbations. Offline only; build CI pending.

- Revisions `f7995ca1` and `d28ffb5f`: actual hosted synthetic Windows N/I events now reach native TSF and the real Rime server. Both alphabet keydowns were accepted and actual composing responses were observed. Worker submission or rendering is still unproven (exit 17); repeat scope and D2D independent tests and cleanup passed. The next revision adds canonical COM identity comparison and fixed gate / actual response stage diagnostics, plus explicit synthetic inline-preedit schema style. No privacy gate relaxed.
- `d28ffb5f` provider wire Windows/Linux Debug and Release CTest 2/2 in all four configurations (PR run [51943279132](https://github.com/seventeenlyc/Hagemi_IME/actions/runs/51943279132)), offline adapter QA complete. No HTTP model call.

- CONFIG-STORE r1: authenticated complete delivery, independent three configurations passed; added alias-safe bounded buffer replacement, strict printable-token format and stronger isolated actual Windows read/write/overwrite/malformed/status/cleanup fixture. Integrated module is not yet connected to Worker/settings, hosted Windows actual fixture pending.

## Earlier historical development records (not current status)

- Small Hagemi delivered Weasel 0.18.0 route, source stubs and palette. Independent review highlighted fail-closed privacy, exact response matching, native build and provenance.
- Doulong verified annotated upstream tag resolves to `4a21139c6cbd7157da36e404369e9ab596b931e6` and locally fetched that source. Upstream unchanged; no Weasel DLL build/install/register occurred.
- Original 3 C++ tests passed locally. During QA, found unknown privacy context treated as safe; late/future responses accepted; unbounded pending/cancel maps; sensitive focus change did not invalidate state; JSON control bytes not escaped. Fixed these in the prototype, added timeout/focus/forged-response/bounded-memory regression assertions. Re-ran 3 C++ test programs and actual mock-worker subprocess smoke (bounded line, blocked unknown, public pinyin, oversized frame, worker restart): all passed via `make test` on Linux.
- Worker is a standalone local stdio mock. It has no model/network/credential/microphone access and does not echo blocked input. The in-memory client contract is not yet connected to this process or native Weasel; do not treat the subprocess test as native TSF or nonblocking Windows integration proof.
- Privacy: only positively classified synthetic public context allowed; production classification, focus cancellation across real TSF sessions, browser/private/secure desktop and deny-list integrations are not implemented. Agent/ASR/Live are interfaces and mock-only, no actual host write capability. Real approval tokens and explicit insertion UI must precede live features.
- Native x64 and x86 Weasel build/installation/typing, performance P99, actual worker transport/crash isolation under TSF, theme loading/rendering, final dependency hashes and binary Corresponding Source remain unverified. Draft PR CI covers cross-platform prototype compilation/tests and exact upstream source pin/palette syntax; it does not certify a Windows input method. Do not merge for release until native acceptance.
- No paid API calls, repository secrets, global installs, or unlicensed graphics.

- First push/PR CI failed before compilation: default checkout initializes SHA-1 and cannot fetch this SHA-256 repo's 64-character object IDs. Independently cloned the branch and fetched exact PR merge ref from a SHA-256 Git repository; both succeeded and matched the connector SHAs. Replaced checkout with explicit object-format-aware init, public ref fetch, and strict expected head verification. The subsequent foundation CI passed; native build remains a separate acceptance gate.

- Foundation CI after SHA-256 checkout fix: push 51913032611, PR 51913037864 all three jobs green, Windows CTest 4/4. Native baseline build automation added separately: official Weasel pinned source, its tracked submodules, Boost 1.84.0, stable librime 1.19.0 binaries, WinSparkle 0.9.2 pinned source/patch; Windows CI must actually build x86/x64 Weasel before claiming native compile success. No install, no publication. Native bridge integration remains separate.

- Independent second review: staged/atomic source pin check (negative mismatch leaves no checkout), strict unsigned decimal request IDs (no wraparound), hex-framed candidates and count/size cap, no retained last_committed, unknown/sensitive mock composing pass-through, bounded AI candidates. Linux 4 tests and negative pin test passed. Added Windows-only asynchronous private-child STDIO client with handle inheritance restricted to its three pipes, latest-wins/cancel and bounded response/deadline; actual Windows compilation/process smoke pending. No actual Weasel TSF integration yet; never pass unknown/ambiguous privacy classification.

- Original native baseline and Windows worker transport both passed; latest pre-bridge head 9493c87775190a8bbe0b5f89009306f18476e1a5e0f33531ea526061241c5d5e ran PR CI 51915351642 all 4 jobs success. This commit adds a tracked native TSF preview patch, dedicated synthetic test host, and build-only automated patched DLL/worker compilation. Patch apply checked locally against official source; Windows native CI and actual isolated desktop typing/rendering remain pending. Preview is not selectable and cannot access other applications.


## 2026-12-26 Agent consent model QA

R1 original offline Debug/Release/UBSan passed. Independent checks identified missing authoritative host, invalid context retention, stale-context submission after invalidation, cross-instance ID collisions on edited instance marker, and invisible summaries. Doulong took over (no second rework), made host context mandatory, bound the full shown plan and qualified IDs, revoked on invalid context/focus loss, hardened Unicode and checked all three local builds. Windows/Linux Debug and Release CI pending. No actual external tool execution.


## Native synthetic end-to-end milestone

Two hosted Windows PR runs (51949181341 and 51950319574) demonstrated actual TSF chat edit lock, real Rime ni input, mock Worker result, successful D2D presentation to a visible candidate HWND, password focus cancellation/hiding, and COM class unregistration. Agent consent tests passed Windows/Linux Debug and Release (four configurations) in 51950319574. No actual cloud APIs or personal computer installation. The subsequent asynchronous preview change uses candidate HWND bounded one-shot timer and a separate fresh synchronous read-only TSF edit lock, with explicit generation/current-context and native-candidate snapshot checks; no keyboard event required. Actual Windows CI for new timer is pending; AI candidates remain non-selectable.


## 2026-12-26 independent native timer and Voice session model

PR 51952499044 native job 160627295748 passed actual Rime/Worker/D2D, independent read-lock timer and explicit async shelf publication without a keyboard event, real chat scope, password focus cancellation/hiding and COM unregister. Voice session R1 original Debug/Release/UBSan passed but independent checks reproduced valid focus/permission change accepting old unpublished context, post-clock-rollback old host, and Unicode tag-only text. Doulong took over without a second rework: require new authoritative host publication after changes, strict latest-candidate validation, expired pending confirmation cleanup, invalid config revocation, extended text guard. All three local builds passed; Win/Linux Debug and Release CI pending. No device/network integration.


## Provider HTTP transport model QA

R1 original Debug/Release/UBSan passed. Independent QA found runtime-enable could activate an unreviewed synchronous transport, requests missing body/JSON Content-Type reached the fake, and mismatched response byte counts were accepted. Doulong took over, hard-disabled live transport at compile-time capability, required the JSON content type and body, rejected inconsistent returned byte counts and eliminated copied validated-request credentials; no actual service call. Final local Debug/Release/UBSan passed, Windows/Linux dual CI pending.


## Provider runtime coordinator QA

Authenticated r1 corrected route and generation rollback; true JSON wire integration initially failed compilation because parse_response parameter order did not match the pinned adapter. Doulong took over without a second rework, fixed the interface and pinned header SHA-256, added final validated transport handoff checks, current-context/request scoped failure counters, exact candidate/expiry publication checks and regressions. Both real protocol shapes are exercised only with synthetic responses and memory credentials. Local tests are separate from hosted Windows/Linux CI. This is not integrated into actual Worker/settings/TSF and no real model or personal credential was used. The synchronous offline handoff is not a guarantee of interruptible real network execution.


## Hosted explicit hotkey and offline runtime worker integration

PR 51963790276 native job 160662814318 proved the isolated TSF preserved Alt+1 command writes the exact synthetic AI text; nonexistent row and replay were refused, mouse selection/native Space and password focus regression passed. This is TSF command simulation, not a physical keystroke. Runtime PR 51965490739 Windows/Linux Debug/Release two tests each passed using real adapters with synthetic transport.

New milestone: a separately compiled `hagemi_provider_fixture_worker` exercises the actual stdin/stdout process through the real JSON wire, in-memory fixture credentials, bounded coordinator and synthetic transport; no network/OS credential access. One admissible request per child; no arbitrary host text, no replay; default `hagemi_worker` binary is unchanged in capability. Explicit build pin and hosted CI-only selection of the test executable as the native worker (digest-checked copy); exact executable preflight verifies both provider envelope shapes, privacy refusal, invalid request refusal and replay refusal before the native test. The native host's actual Rime/TSF/D2D/selection regression with this fixture remains pending CI. No production provider, settings, user data, or distribution claim.
