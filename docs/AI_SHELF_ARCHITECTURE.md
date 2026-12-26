# AI suggestion shelf: reviewed architecture and offline Phase A

The native Rime candidate list, numbering, paging, selection and learned dictionary
remain independent from a separately rendered 0–3-row AI shelf. Prefer a distinct
drawing region inside the existing no-activate WeaselUI candidate window for
DPI/position/lifetime alignment. Do not intermingle native and generated indices.
An explicit configurable AI action is needed; no global default Alt shortcut in
arbitrary apps until conflict testing, opt-in and appropriate scope.

Phase A defines the dependency-free, UI-thread-owned `src/ai_shelf/session.hpp`
state model and `budget.hpp` fake-provider accounting model. Synthetic tests
drive monotonic time and returned candidates directly; this does not connect
these classes to native TSF or create any HTTP requests. A process-instance nonce
plus composition/revision/request identity separates stale or reordered results.
A caller must positively verify app, actual input scope and focus on every
request/result/draw/selection and again under the actual TSF edit lock; a ticket
can be consumed once and must never auto-insert. No clipboard, committed text,
surrounding document, or credential is captured. Keep the current transport
until a separately tested framed version is implemented; the model does not
implement a v2 wire format.

Current mock-only limits: input lowercase ASCII pinyin 1–64 bytes, 150ms
debounce, 500ms freshness deadline, up to 3 strict UTF-8 candidates of 256
bytes each, no control formatting or duplicate rows. No real token charge
assumption. The budget model exercises rate intervals, daily estimated caps,
one in-flight reservation and three-failure/60-second circuit without real
provider calls. Persistent usage accounting, trusted clock/day source, nonce
allocation, actual API cancellation and robust provider validators are future
integration work. In particular same-user OS credential storage is not an
OS-enforced process isolation boundary; production must document and test its
threat model. Never use the settings UI's mock key status as actual authorization.

Next: integrate a visual shelf component into WeaselUI, add a fresh explicit
selection path and atomic TSF commit with revalidation, and verify these in a
disposable Windows environment. Then add a separately consented, bounded
Provider integration using genuine credential status; real API calls need the
user to configure their own key. Agent, ASR, and Live are separate capabilities
with independent default-off consent, single-action approval or session grants.
Nothing in this Phase A test authorizes microphone capture, external actions,
or network traffic.
